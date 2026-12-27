# nfld for AArch64 (little-endian ELF): its relocations, what they need, the PLT and the branches that reach too far. The rest is
# scripts/nfld.rb's, which loads this file (docs/notes/nfld.md).

module Nfld
  # adrp reg, the page of an address
  def self.adrp(reg, address, place)
    v = (address >> 12) - (place >> 12)
    0x90000000 | (v & 3) << 29 | (v >> 2 & 0x7ffff) << 5 | reg
  end

  class Aarch64Linker < Linker
    # The relocations of an adrp, whose place in a page can be one of an erratum's
    PAGE_TYPES = [275, 276, 311, 513, 518, 541, 562].to_h { |t| [t, true] }.freeze
    REACH = 0x8000000 # of a branch, either way
    ISLAND_EVERY = 0x4000000 # bytes of code between two islands
    NOP = 0xd503201f

    def initialize(options)
      super
      @sites = []    # where Cortex-A53's erratum 843419 can be: [section, offset of an adrp, relocation type, symbol, addend]
      @islands = []  # code of nfld's own between the inputs' (Island)
      @island_of = {} # a section -> the island after it
      @bent = {}     # a section -> {the offset of an adrp that is in the island -> its place there}
    end

    def dynamic_types
      @r_word = 257
      @r_copy = 1024
      @r_glob = 1025
      @r_jump = 1026
      @r_relative = 1027
      @r_module = 1028
      @r_dtpoff = 1029
      @r_tpoff = 1030
      @r_desc = 1031
      @r_irelative = 1032
    end

    def machine_page = 0x10000 # (some kernels have pages of 64 KB)

    def machine_interp = "/lib/ld-linux-aarch64.so.1"

    def machine_dirs = %w[/lib/aarch64-linux-gnu /usr/lib/aarch64-linux-gnu]

    def plt_head_size = 32

    # The thread pointer is at 16 bytes of the C library's, which the program's variables follow.
    def thread_pointer = @tls_start - (@tls.nil? ? 16 : Nfld.align(16, @tls_align))

    def tls_module_base = @tls_start

    # ---- what the relocations need

    def scan
      table = @globals["_GLOBAL_OFFSET_TABLE_"]
      @got << [nil, :dynamic] if !table.nil? && table.kind < WEAK # (older C libraries find _DYNAMIC in its first word)
      errata = @o.fix_843419
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || s.out.nil? || s.rela.nil? || s.flags & SHF_ALLOC == 0
          rels = relocations(s)
          code = errata && s.flags & SHF_EXEC != 0
          i = 1
          n = rels.size
          while i < n
            info = rels[i]
            type = info & 0xffffffff
            sym = obj.symbol(info >> 32)
            if type == 283 && sym.plt >= 0 # (one more call of a library's function)
              i += 3
              next
            end
            if type > 299 || (@pic && type < 273) || sym.type == STT_IFUNC || sym.kind < WEAK || (@shared && !sym.name.nil?)
              scan_one(obj, s, rels, i, type, sym)
            end
            @sites << [s, rels[i - 1], type, sym, rels[i + 1]] if code && PAGE_TYPES.key?(type) && erratum?(s, rels[i - 1])
            i += 3
          end
        end
      end
    end

    def scan_one(obj, s, rels, i, type, sym)
      return if type == 0 || type == 256
      dyn = preemptible?(sym)
      return if undefined?(obj, s, sym, dyn)
      addend = rels[i + 1]
      case type
      when 257 then scan_word(obj, s, rels[i - 1], sym, addend, dyn)
      when 282, 283, 314, 279, 280 # a branch, or a distance that a PLT entry will do for
        need_plt(sym, :addr) if dyn
      when 258, 259, 263..272 # an address in fewer bits, or in parts of 16
        if dyn then need_address(obj, s, sym, type)
        elsif @pic && moves?(sym) then not_pic(obj, s, sym, type)
        end
      when 260..262, 273..278, 284..286, 299, 287..293 then need_address(obj, s, sym, type) if dyn
      when 307, 308 then not_pic(obj, s, sym, type) if dyn
      when 311, 312 then need_got(sym) unless direct_got?(obj, s, rels[i - 1], type, sym, addend)
      when 309, 310, 313, 315 then need_got(sym)
      when 512..516 then need_gd(sym)
      when 517..519
        if @module_got < 0
          @module_got = @got.size
          @got << [nil, :module] << [nil, :dtpoff]
        end
      when 539, 540, 543 then need_gottp(sym)
      when 541, 542 then need_gottp(sym) if @shared || dyn
      when 544..559, 570, 571 then not_pic(obj, s, sym, type) if @shared || dyn
      when 562, 563, 564, 569
        if @shared then sym.desc = slots(sym, :desc, :zero) if sym.desc < 0
        elsif dyn then need_gottp(sym)
        end
      end
    end

    # Whether `adrp x, :got:foo` and `ldr y, [x, :got_lo12:foo]` can be `adrp x, foo` and `add y, x, :lo12:foo`: foo's address is the
    # output's own. When one use of a name has to have the slot, there is one and every use loads it.
    def direct_got?(obj, s, off, type, sym, addend)
      return false if !moves?(sym) || preemptible?(sym) || addend != 0
      at = s.pos + off
      type == 311 || (obj.data.getbyte(at + 3) == 0xf9 && obj.data.getbyte(at + 2) & 0xc0 == 0x40)
    end

    # Whether the adrp at `off` starts a sequence that Cortex-A53's erratum 843419 is about, were it at the end of a page: a load or
    # store, and in one of the two instructions after it a load or store whose address starts with the adrp's register
    def erratum?(s, off)
      return false if off + 12 > s.size
      data = s.obj.data
      at = s.pos + off
      reg = data.getbyte(at) & 31
      return false if data.getbyte(at + 7) & 0x0a != 0x08
      uses_page?(data, at + 8, reg) || (off + 16 <= s.size && uses_page?(data, at + 12, reg))
    end

    def uses_page?(data, at, reg)
      data.getbyte(at + 3) & 0x3b == 0x39 && (data.getbyte(at) >> 5 | data.getbyte(at + 1) << 3) & 31 == reg
    end

    # ---- islands: branches that reach further than 128 MB, and adrp instructions moved from the end of a page

    class Island
      attr_reader :section, :entries, :places

      def initialize(section)
        @section = section
        @entries = [] # 16 bytes each: [symbol, addend], or [nil, section, offset, relocation type, symbol, addend] of an adrp
        @places = {}  # [symbol, addend] -> its entry's number
      end
    end

    # What is in an island depends on the addresses, and these on the islands' sizes: again until no island grows.
    def place_islands
      loop do
        grown = false
        @sites.each { |site| grown = true if bend(site) }
        code = @outs.select { |out| out.flags & SHF_EXEC != 0 }
        if !code.empty? && code.map { |out| out.addr + out.size }.max - code.map(&:addr).min >= REACH
          code.each do |out|
            out.inputs.each { |s| grown = true if !s.obj.nil? && !s.rela.nil? && far_branches(s) }
          end
        end
        break unless grown
        layout
      end
    end

    # The island after a section: the output section gets one for each 64 MB, the last at its end.
    def island(s)
      found = @island_of[s]
      return found unless found.nil?
      inputs = []
      waiting = []
      room = 0
      s.out.inputs.each do |input|
        inputs << input
        waiting << input
        room += input.size
        inputs << put_island(s.out, waiting) if room >= ISLAND_EVERY
        next if room < ISLAND_EVERY
        waiting = []
        room = 0
      end
      inputs << put_island(s.out, waiting) unless waiting.empty?
      s.out.inputs = inputs
      @island_of[s]
    end

    def put_island(out, inputs)
      section = Section.new(nil, out.name, SHT_PROGBITS, SHF_ALLOC | SHF_EXEC, 0, 16, 0)
      section.out = out
      out.align = 16 if out.align < 16
      made = Island.new(section)
      @islands << made
      inputs.each { |s| @island_of[s] = made }
      section
    end

    def add_entry(island, entry)
      island.entries << entry
      island.section.size = 16 * island.entries.size
      island.entries.size - 1
    end

    # An adrp at the end of a page goes to the island, unless the page it gives is near enough for an adr.
    def bend(site)
      s, off, type, sym, addend = site
      return false if s.addr + off & 0xfff < 0xff8 || !@bent[s].nil? && @bent[s].key?(off)
      page = page_wanted(type, sym, addend)
      return false if page.nil? || near_page?(page, s.addr + off)
      (@bent[s] ||= {})[off] = add_entry(island(s), [nil, s, off, type, sym, addend])
      true
    end

    def near_page?(page, place) = page - place >= -0x100000 && page - place < 0x100000

    def far_branches(s)
      rels = relocations(s)
      obj = s.obj
      grown = false
      i = 0
      n = rels.size
      while i < n
        type = rels[i + 1] & 0xffffffff
        if type == 283 || type == 282
          sym = obj.symbol(rels[i + 1] >> 32)
          if sym.plt >= 0 || sym.kind >= WEAK
            v = target(sym) + rels[i + 2] - s.addr - rels[i]
            if v < -REACH || v >= REACH
              key = [sym, rels[i + 2]]
              places = island(s).places
              unless places.key?(key)
                places[key] = add_entry(island(s), key)
                grown = true
              end
            end
          end
        end
        i += 3
      end
      grown
    end

    def write_islands(out)
      @islands.each do |island|
        start = island.section.addr
        island.entries.each_with_index do |entry, i|
          place = start + 16 * i
          at = file_pos(island.section) + 16 * i
          if entry[0].nil? # adrp x, page; b back
            _, s, off, type, sym, addend = entry
            reg = s.obj.data.getbyte(s.pos + off) & 31
            put32(out, at, adrp(reg, page_wanted(type, sym, addend), place))
            put32(out, at + 4, 0x14000000 | (s.addr + off - place) >> 2 & 0x3ffffff)
            put32(out, at + 8, NOP)
          else # adrp x16, page; add x16, x16, #low; br x16
            to = target(entry[0]) + entry[1]
            put32(out, at, adrp(16, to, place))
            put32(out, at + 4, 0x91000210 | (to & 0xfff) << 10)
            put32(out, at + 8, 0xd61f0200)
          end
          put32(out, at + 12, NOP)
        end
      end
    end

    # ---- the relocations

    def word(out, at) = out.getbyte(at) | out.getbyte(at + 1) << 8 | out.getbyte(at + 2) << 16 | out.getbyte(at + 3) << 24

    def adrp(reg, address, place) = Nfld.adrp(reg, address, place)

    # The address whose page an adrp's relocation asks for, or nil when the instruction becomes another one
    def page_wanted(type, sym, addend)
      case type
      when 275, 276
        addend = string_addend(sym, addend) if merged?(sym)
        address(sym) + addend
      when 311 then (sym.got >= 0 ? got_slot(sym.got) : address(sym)) + addend
      when 513 then got_slot(sym.gd) + addend
      when 518 then got_slot(@module_got) + addend
      when 541 then sym.gottp >= 0 ? got_slot(sym.gottp) + addend : nil
      when 562 then sym.desc >= 0 ? got_slot(sym.desc) + addend : sym.gottp >= 0 ? got_slot(sym.gottp) + addend : nil
      end
    end

    def put_page(out, at, place, s, sym, type, to)
      reg = out.getbyte(at) & 31
      v = (to >> 12) - (place >> 12)
      fits(v, -0x100000, 0xfffff, s.obj, s, sym, type) if v < -0x100000 || v > 0xfffff
      if place & 0xfff >= 0xff8 && @o.fix_843419
        off = place - s.addr
        entry = @bent[s].nil? ? nil : @bent[s][off]
        if !entry.nil?
          return put32(out, at, 0x14000000 | (@island_of[s].section.addr + 16 * entry - place) >> 2 & 0x3ffffff)
        elsif near_page?(to & -0x1000, place) && s.flags & SHF_EXEC != 0
          return put32(out, at, 0x10000000 | adr_bits((to & -0x1000) - place) | reg)
        end
      end
      put32(out, at, 0x90000000 | (v & 3) << 29 | (v >> 2 & 0x7ffff) << 5 | reg)
    end

    def adr_bits(v) = (v & 3) << 29 | (v >> 2 & 0x7ffff) << 5

    # The twelve bits of a load's, a store's or an add's immediate, in units of 1 << scale bytes
    def put_low(out, at, v, scale, s, sym, type)
      low = v & 0xfff
      error("#{s.obj.name}(#{s.name}): relocation #{type} against #{sym.name || "a local symbol"}: its place is no multiple of #{1 << scale}") if low & (1 << scale) - 1 != 0
      put32(out, at, word(out, at) & 0xffc003ff | low >> scale << 10)
    end

    # Bits 16 * part and up of v in a movz or movk; signed: in a movz or movn, by v's sign
    def put_part(out, at, v, part, signed = false)
      w = word(out, at) & 0xffe0001f
      if signed
        w = w & 0x9fffffff | (v < 0 ? 0 : 0x40000000)
        v = ~v if v < 0
      end
      put32(out, at, w | (v >> 16 * part & 0xffff) << 5)
    end

    # 19 bits of a distance in words (a conditional branch, a load of a near place)
    def put_near(out, at, v, s, sym, type)
      fits(v, -0x100000, 0xfffff, s.obj, s, sym, type)
      put32(out, at, word(out, at) & 0xff00001f | (v >> 2 & 0x7ffff) << 5)
    end

    def branch(out, at, place, sym, addend, s, type)
      return put32(out, at, word(out, at) & 0xfc000000 | 1) if sym.kind < WEAK && sym.plt < 0 # (an undefined weak function: go on)
      v = target(sym) + addend - place
      if v < -REACH || v >= REACH
        entry = @island_of[s].nil? ? nil : @island_of[s].places[[sym, addend]]
        return fits(v, -REACH, REACH - 1, s.obj, s, sym, type) if entry.nil?
        v = @island_of[s].section.addr + 16 * entry - place
      end
      put32(out, at, word(out, at) & 0xfc000000 | v >> 2 & 0x3ffffff)
    end

    def relocate_piece(out, base, s, rels, _skip)
      obj = s.obj
      addresses = obj.addresses
      alloc = s.flags & SHF_ALLOC != 0
      delta = base - s.addr
      n = rels.size
      i = 0
      strings = nil # (as in Linker#relocate_piece)
      strings_info = -1
      strings_addr = 0
      while i < n
        off = rels[i]
        info = rels[i + 1]
        addend = rels[i + 2]
        if info == strings_info && !strings.nil?
          put32(out, base + off, strings[addend] + strings_addr)
          i += 3
          next
        end
        type = info & 0xffffffff
        data = type == 257 || type == 258 # (ABS64 and ABS32: nearly all of what debug information has)
        if data
          v = addresses[info >> 32]
          unless v.nil?
            v += addend
            if type == 257
              put64(out, base + off, v)
            else
              fits(v, -0x80000000, 0xffffffff, obj, s, obj.symbol(info >> 32), type) if v < 0 || v > 0xffffffff
              put32(out, base + off, v)
            end
            i += 3
            next
          end
        end
        sym = obj.symbol(info >> 32)
        place = s.addr + off
        if data && merged?(sym)
          v = address(sym) + string_addend(sym, addend)
          fits(v, 0, 0xffffffff, obj, s, sym, type) if type == 258
          type == 257 ? put64(out, base + off, v) : put32(out, base + off, v)
          if type == 258 && sym.value == 0 && address(sym) + sym.section.out.size <= 0xffffffff
            strings = sym.section.strings
            strings_info = info
            strings_addr = address(sym)
          end
        elsif !alloc && sym.kind < WEAK && !sym.canonical # (a dropped function's debug information)
          v = s.name == ".debug_ranges" || s.name == ".debug_loc" ? 1 : 0
          type == 257 ? put64(out, base + off, v) : type == 0 || put32(out, base + off, v)
        elsif data
          addresses[info >> 32] = address(sym)
          next # (now with the address)
        elsif type == 283 || type == 282
          branch(out, place + delta, place, sym, addend, s, type)
        elsif type != 0 && type != 256
          apply(out, place + delta, place, type, sym, addend, s, alloc)
        end
        i += 3
      end
      0
    end

    # How many bytes, as a power of two, the relocations of a load's or store's low twelve bits have: 0 for an add's
    SCALES = { 277 => 0, 278 => 0, 284 => 1, 285 => 2, 286 => 3, 299 => 4,
               549 => 0, 550 => 0, 551 => 0, 552 => 0, 553 => 0, 554 => 1, 555 => 1, 556 => 2, 557 => 2, 558 => 3, 559 => 3, 570 => 4, 571 => 4,
               528 => 0, 529 => 0, 530 => 0, 531 => 0, 532 => 0, 533 => 1, 534 => 1, 535 => 2, 536 => 2, 537 => 3, 538 => 3, 572 => 4,
               573 => 4 }.freeze
    # Those among them that check that nothing is above the twelve bits
    CHECKED = [550, 552, 554, 556, 558, 570, 529, 531, 533, 535, 537, 572].to_h { |t| [t, true] }.freeze

    def apply(out, at, place, type, sym, addend, s, _alloc)
      obj = s.obj
      addend = string_addend(sym, addend) if merged?(sym)
      case type
      when 275, 276 then put_page(out, at, place, s, sym, type, address(sym) + addend)
      when 277, 278, 284, 285, 286, 299 then put_low(out, at, address(sym) + addend, SCALES[type], s, sym, type)
      when 311 then put_page(out, at, place, s, sym, type, page_wanted(type, sym, addend))
      when 312 # ldr x, [x, :got_lo12:foo] -> add x, x, :lo12:foo
        if sym.got >= 0 then put_low(out, at, got_slot(sym.got) + addend, 3, s, sym, type)
        else put32(out, at, 0x91000000 | word(out, at) & 0x3ff | (address(sym) + addend & 0xfff) << 10)
        end
      when 261, 314 # PREL32, PLT32
        v = (type == 314 ? target(sym) : address(sym)) + addend - place
        fits(v, -0x80000000, 0xffffffff, obj, s, sym, type)
        put32(out, at, v)
      when 260 then put64(out, at, address(sym) + addend - place)
      when 259, 262 # ABS16, PREL16
        v = address(sym) + addend - (type == 262 ? place : 0)
        fits(v, -0x8000, 0xffff, obj, s, sym, type)
        put_bytes(out, at, [v & 255, v >> 8 & 255])
      when 263..269 # MOVW_UABS_G0, G0_NC, G1, G1_NC, G2, G2_NC, G3
        v = address(sym) + addend
        part = (type - 263) / 2
        fits(v, 0, (1 << 16 * part + 16) - 1, obj, s, sym, type) if type & 1 == 1 && part < 3
        put_part(out, at, v, part)
      when 270, 271, 272 # MOVW_SABS_G0 to G2
        v = address(sym) + addend
        fits(v, -(1 << 16 * (type - 270) + 16), (1 << 16 * (type - 270) + 16) - 1, obj, s, sym, type)
        put_part(out, at, v, type - 270, true)
      when 287..293 # MOVW_PREL_G0, G0_NC, ... G3
        part = (type - 287) / 2
        put_part(out, at, address(sym) + addend - place, part, type & 1 == 1)
      when 273 then put_near(out, at, address(sym) + addend - place, s, sym, type) # LD_PREL_LO19
      when 280 then put_near(out, at, sym.kind < WEAK && sym.plt < 0 ? 4 : target(sym) + addend - place, s, sym, type) # CONDBR19
      when 279 # TSTBR14
        v = sym.kind < WEAK && sym.plt < 0 ? 4 : target(sym) + addend - place
        fits(v, -0x8000, 0x7fff, obj, s, sym, type)
        put32(out, at, word(out, at) & 0xfff8001f | (v >> 2 & 0x3fff) << 5)
      when 274 # ADR_PREL_LO21
        v = address(sym) + addend - place
        fits(v, -0x100000, 0xfffff, obj, s, sym, type)
        put32(out, at, word(out, at) & 0x9f00001f | adr_bits(v))
      when 307 then put64(out, at, address(sym) + addend - @got_base) # GOTREL64
      when 308 then put32(out, at, address(sym) + addend - @got_base) # GOTREL32
      when 309 then put_near(out, at, got_slot(sym.got) + addend - place, s, sym, type) # GOT_LD_PREL19
      when 310, 313 # LD64_GOTOFF_LO15, LD64_GOTPAGE_LO15
        v = got_slot(sym.got) + addend - (type == 310 ? @got_base : @got_base & -0x1000)
        fits(v, 0, 0x7fff, obj, s, sym, type)
        put32(out, at, word(out, at) & 0xffc003ff | (v >> 3 & 0xfff) << 10)
      when 315 then put32(out, at, got_slot(sym.got) + addend - place) # GOTPCREL32
      else return apply_tls(out, at, place, type, sym, addend, s)
      end
      0
    end

    def apply_tls(out, at, place, type, sym, addend, s)
      obj = s.obj
      case type
      when 544..548 # TLSLE_MOVW_TPREL_G2, G1, G1_NC, G0, G0_NC
        part = [2, 1, 1, 0, 0][type - 544]
        put_part(out, at, tpoff(sym) + addend, part, type != 546 && type != 548)
      when 549..559, 570, 571 then put_offset(out, at, tpoff(sym) + addend, type, s, sym, type == 549)
      when 541 # TLSIE_ADR_GOTTPREL_PAGE21: adrp x, slot -> movz x, #high, lsl 16
        if sym.gottp >= 0 then put_page(out, at, place, s, sym, type, page_wanted(type, sym, addend))
        else put32(out, at, 0xd2a00000 | out.getbyte(at) & 31 | (tpoff(sym) + addend >> 16 & 0xffff) << 5)
        end
      when 542 # TLSIE_LD64_GOTTPREL_LO12_NC: ldr x, [x, slot] -> movk x, #low
        if sym.gottp >= 0 then put_low(out, at, got_slot(sym.gottp) + addend, 3, s, sym, type)
        else
          v = tpoff(sym) + addend
          w = word(out, at)
          if w & 31 == w >> 5 & 31 then put32(out, at, 0xf2800000 | w & 31 | (v & 0xffff) << 5)
          else # (another register: it does not have the high half)
            raise Unsupported, "#{obj.name}(#{s.name}): a GOTTPREL sequence nfld does not know" if v > 0xffff
            put32(out, at, 0xd2800000 | w & 31 | v << 5)
          end
        end
      when 539 then put_part(out, at, got_slot(sym.gottp) + addend - place, 1, true)
      when 540 then put_part(out, at, got_slot(sym.gottp) + addend - place, 0)
      when 543 then put_near(out, at, got_slot(sym.gottp) + addend - place, s, sym, type)
      when 562 # TLSDESC_ADR_PAGE21: adrp x0, desc -> adrp x0, slot, or movz x0, #high, lsl 16
        to = page_wanted(type, sym, addend)
        if to.nil? then put32(out, at, 0xd2a00000 | (tpoff(sym) + addend >> 16 & 0xffff) << 5)
        else
          expect(out, at, 0x9f00001f, 0x90000000, s, "TLSDESC") if sym.desc < 0
          put_page(out, at, place, s, sym, type, to)
        end
      when 563 # TLSDESC_LD64_LO12: ldr x1, [x0, desc] (or another register than x1) -> ldr x0, [x0, slot], or movk x0, #low
        if sym.desc >= 0 then return put_low(out, at, got_slot(sym.desc) + addend, 3, s, sym, type)
        end
        expect(out, at, 0xffc003e0, 0xf9400000, s, "TLSDESC")
        if sym.gottp >= 0 then put32(out, at, 0xf9400000 | (got_slot(sym.gottp) + addend & 0xfff) >> 3 << 10)
        else put32(out, at, 0xf2800000 | (tpoff(sym) + addend & 0xffff) << 5)
        end
      when 564 # TLSDESC_ADD_LO12: add x0, x0, desc -> nop
        sym.desc >= 0 ? put_low(out, at, got_slot(sym.desc) + addend, 0, s, sym, type) : put32(out, at, NOP)
      when 569 then put32(out, at, NOP) if sym.desc < 0 # TLSDESC_CALL: blr x1 -> nop
      when 512 # TLSGD_ADR_PREL21
        put32(out, at, word(out, at) & 0x9f00001f | adr_bits(got_slot(sym.gd) + addend - place))
      when 513, 518 then put_page(out, at, place, s, sym, type, page_wanted(type, sym, addend))
      when 514 then put_low(out, at, got_slot(sym.gd) + addend, 0, s, sym, type)
      when 519 then put_low(out, at, got_slot(@module_got) + addend, 0, s, sym, type)
      when 517 then put32(out, at, word(out, at) & 0x9f00001f | adr_bits(got_slot(@module_got) + addend - place))
      when 523..527 # TLSLD_MOVW_DTPREL_G2, G1, G1_NC, G0, G0_NC
        put_part(out, at, dtpoff(sym) + addend, [2, 1, 1, 0, 0][type - 523], type != 525 && type != 527)
      when 528..538, 572, 573 then put_offset(out, at, dtpoff(sym) + addend, type, s, sym, type == 528)
      when 1029 then put64(out, at, dtpoff(sym) + addend) # TLS_DTPREL64 (debug information)
      else raise Unsupported, "#{obj.name}(#{s.name}): relocation type #{type} is not supported"
      end
      0
    end

    def dtpoff(sym) = sym.kind < WEAK ? 0 : address(sym) - @tls_start

    # Twelve bits of a thread-local variable's offset: the high ones of 24 for an add with lsl 12, else the low ones
    def put_offset(out, at, v, type, s, sym, high)
      if high
        fits(v, 0, 0xffffff, s.obj, s, sym, type)
        return put32(out, at, word(out, at) & 0xffc003ff | (v >> 12 & 0xfff) << 10)
      end
      fits(v, 0, 0xfff, s.obj, s, sym, type) if CHECKED.key?(type)
      put_low(out, at, v, SCALES[type], s, sym, type)
    end

    def expect(out, at, mask, want, s, what)
      return if word(out, at) & mask == want
      raise Unsupported, "#{s.obj.name}(#{s.name}): a #{what} sequence nfld does not know"
    end

    # ---- the PLT

    def write_own(out)
      super
      write_islands(out)
    end

    # adrp x16, slot; ldr x17, [x16, #slot]; add x16, x16, #slot; br x17
    def write_plt_entry(out, at, entry, slot)
      put32(out, at, adrp(16, slot, entry))
      put32(out, at + 4, 0xf9400211 | (slot & 0xfff) >> 3 << 10)
      put32(out, at + 8, 0x91000210 | (slot & 0xfff) << 10)
      put32(out, at + 12, 0xd61f0220)
    end

    # The functions found at their first call: until then a slot of .got.plt has the first entry, which calls the dynamic linker
    # (.got.plt's third word) with the slot's address, from which that has the relocation's number.
    def write_lazy(out)
      plt = @plt_section.addr
      at = file_pos(@plt_section)
      got = @gotplt_section.addr
      put32(out, at, 0xa9bf7bf0) # stp x16, x30, [sp, #-16]!
      write_plt_entry(out, at + 4, plt + 4, got + 16)
      3.times { |i| put32(out, at + 20 + 4 * i, NOP) }
      words = [@dynamic_section.addr, 0, 0]
      rows = []
      @lazies.each_with_index do |sym, n|
        slot = got + 24 + 8 * n
        off = @plt_head + 16 * sym.plt
        write_plt_entry(out, at + off, plt + off, slot)
        words << plt
        rows << slot << (sym.dyn << 32 | @r_jump) << 0
      end
      out[file_pos(@gotplt_section), 8 * words.size] = words.pack("Q<*")
      out[file_pos(@jump_section), 8 * rows.size] = rows.pack("q<*")
    end

    # DT_AARCH64_VARIANT_PCS: a function called through the PLT keeps more registers than others
    def machine_entries(rows)
      rows << [0x70000005, :number, 0] if @plt.any? { |sym, _| sym.pcs && preemptible?(sym) }
    end
  end
end
