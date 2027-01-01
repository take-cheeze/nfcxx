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
    PAGE_REACH = 0x100000000 # of an adrp
    ISLAND_EVERY = 0x4000000 # bytes of code between two islands
    NOP = 0xd503201f

    def initialize(options)
      super
      @sites = []    # where Cortex-A53's erratum 843419 can be: [section, offset of an adrp, relocation type, symbol, addend]
      @islands = []  # code of nfld's own between the inputs' (Island)
      @island_of = {} # a section -> the island after it
      @landings = {} # [symbol, addend] -> [island, entry]: a `bti c` beside a function without one, for the branches of other islands
      @bti = false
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

    # (with a `bti c` first when the output is marked for BTI: an island's branch and a function's address can be an entry's)
    def plt_entry_size = @bti || @o.pac_plt ? 24 : 16

    # What every object of the program is marked with: 1 for BTI, 2 for PAC, 4 for GCS
    def self.features(objects, force)
      all = 7
      objects.each do |obj|
        its = obj.features || 0
        $stderr.puts "nfld: warning: #{obj.name}: -z force-bti, but it is not marked for BTI" if force && its & 1 == 0
        all &= its
      end
      all = 0 if objects.empty?
      force ? all | 1 : all
    end

    def self.property_note(features) = features == 0 ? nil : [4, 16, 5].pack("V3") + "GNU\0".b + [0xc0000000, 4, features, 0].pack("V4")

    def property_note
      features = Aarch64Linker.features(@objects, @o.force_bti)
      @bti = features & 1 != 0
      Aarch64Linker.property_note(features)
    end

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
      when 312
        if sym.plt >= 0 && !dyn && sym.type == STT_IFUNC && stores?(obj, s.pos + rels[i - 1])
          sym.got = @plt[sym.plt][1] # (str x, [y, :got_lo12:foo]: the program itself fills in what foo's PLT entry jumps through)
        else
          need_got(sym) unless direct_got?(obj, s, rels[i - 1], type, sym, addend)
        end
      when 311 then need_got(sym) unless direct_got?(obj, s, rels[i - 1], type, sym, addend)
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

    def stores?(obj, at) = obj.data.getbyte(at + 3) == 0xf9 && obj.data.getbyte(at + 2) & 0xc0 == 0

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
        @entries = [] # 16 bytes each: [symbol, addend], [nil, symbol, addend] of a landing, [nil, section, offset, instruction]
                      # of a multiply, [symbol, addend, nil, nil, nil] and an empty one of a branch over 4 GB, or [nil, section, offset, relocation type, symbol, addend] of an adrp
        @places = {}  # [symbol, addend] -> its entry's number
      end
    end

    # Cortex-A53's erratum 835769: a 64-bit multiply-accumulate right after a load or store can give a wrong result, unless it needs what
    # is loaded. It goes to the island (@patches: a section -> [its place, its entry there] each).
    def find_multiplies
      @objects.each do |obj|
        code = obj.sections.select { |s| !s.nil? && !s.out.nil? && s.type == SHT_PROGBITS && s.flags & (SHF_EXEC | SHF_ALLOC) == SHF_EXEC | SHF_ALLOC }
        next if code.empty?
        marks = marks_of(obj)
        code.each do |s|
          words = obj.data.byteslice(s.pos, s.size / 4 * 4).unpack("V*")
          found = []
          i = 1
          while i < words.size
            w = words[i]
            found << i if w & 0xff000000 == 0x9b000000 && [0, 1, 5].include?(w >> 21 & 7) && w >> 10 & 31 != 31 && before_multiply?(words[i - 1], w)
            i += 1
          end
          found.reject! { |k| !code_at?(marks[s], 4 * k) || !code_at?(marks[s], 4 * k - 4) }
          @patches[s] = found.map { |k| [4 * k, add_entry(island(s), [nil, s, 4 * k, words[k]])] } unless found.empty?
        end
      end
      !@patches.empty?
    end

    # A section -> [place, whether code starts there] each, in order: the mapping symbols $x and $d
    def marks_of(obj)
      marks = {}
      i = 1
      while i < obj.first_global
        name = obj.symbol_name(i)
        if name.start_with?("$x", "$d")
          sym = obj.symbol(i)
          (marks[sym.section] ||= []) << [sym.value, name.start_with?("$x")] unless sym.section.nil?
        end
        i += 1
      end
      marks.each_value { |list| list.sort_by!(&:first) }
      marks
    end

    def code_at?(marks, off)
      return true if marks.nil?
      last = marks.reverse_each.find { |at, _| at <= off }
      last.nil? || last[1]
    end

    # Whether w is a load or store that the multiply does not wait for
    def before_multiply?(w, multiply)
      return false if w & 0x0a000000 != 0x08000000
      return true if w & 0x04000000 != 0 # (of a vector register)
      pair = w & 0x3a000000 == 0x28000000
      load = if w & 0x3b000000 == 0x18000000 then true # (a literal)
             elsif pair || w & 0x3f000000 == 0x08000000 then w & 0x00400000 != 0
             else w & 0x00c00000 != 0
             end
      return true unless load
      needs = [multiply >> 5 & 31, multiply >> 16 & 31, multiply >> 10 & 31]
      !needs.include?(w & 31) && !(pair && needs.include?(w >> 10 & 31))
    end

    def patch(out, at, s)
      list = @patches[s]
      return if list.nil?
      island = @island_of[s].section.addr
      list.each { |off, entry| put32(out, at + off, 0x14000000 | (island + 16 * entry - s.addr - off) >> 2 & 0x3ffffff) }
    end

    # What is in an island depends on the addresses, and these on the islands' sizes: again until no island grows.
    def place_islands
      layout if @o.fix_835769 && find_multiplies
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
              land(key) if @bti
              unless places.key?(key)
                long = v.abs >= PAGE_REACH - 2 * ISLAND_EVERY
                places[key] = add_entry(island(s), long ? key + [nil, nil, nil] : key)
                add_entry(island(s), []) if long
                grown = true
              end
            end
          end
        end
        i += 3
      end
      grown
    end

    LANDS = [0xd503245f, 0xd50324df, 0xd503233f, 0xd503237f].to_h { |w| [w, true] }.freeze # bti c, bti jc, paciasp, pacibsp

    # In a program marked for BTI an island's `br` may only go to a `bti c` or the like. A function that is only called by `bl` can be
    # without one: it gets one in the island of its own section, with a plain branch to it.
    def land(key)
      sym, addend = key
      s = sym.section
      return if sym.plt >= 0 || @landings.key?(key) || s.nil? || s.obj.nil? || s.out.nil?
      at = sym.value + addend
      return if at < 0 || at + 4 > s.size || LANDS.key?(s.obj.data.byteslice(s.pos + at, 4).unpack1("V"))
      near = island(s)
      @landings[key] = [near, add_entry(near, [nil, sym, addend])]
    end

    def write_islands(out)
      @islands.each do |island|
        start = island.section.addr
        island.entries.each_with_index do |entry, i|
          place = start + 16 * i
          at = file_pos(island.section) + 16 * i
          next if entry.empty? # (the second half of the one before it)
          if entry.size == 4 # the multiply-accumulate; b back
            put32(out, at, entry[3])
            put32(out, at + 4, 0x14000000 | (entry[1].addr + entry[2] - place) >> 2 & 0x3ffffff)
            put32(out, at + 8, NOP)
          elsif entry.size == 3 # bti c; b function
            put32(out, at, 0xd503245f)
            put32(out, at + 4, 0x14000000 | (address(entry[1]) + entry[2] - place - 4) >> 2 & 0x3ffffff)
            put32(out, at + 8, NOP)
          elsif entry.size == 5 # ldr x16, distance; adr x17, .; add x16, x16, x17; br x16; the distance
            near, number = @landings[entry.first(2)]
            to = near.nil? ? target(entry[0]) + entry[1] : near.section.addr + 16 * number
            put32(out, at, 0x58000090)
            put32(out, at + 4, 0x10000011)
            put32(out, at + 8, 0x8b110210)
            put32(out, at + 12, 0xd61f0200)
            put64(out, at + 16, to - place - 4)
            put32(out, at + 24, NOP)
            put32(out, at + 28, NOP)
            next
          elsif entry[0].nil? # adrp x, page; b back
            _, s, off, type, sym, addend = entry
            reg = s.obj.data.getbyte(s.pos + off) & 31
            put32(out, at, adrp(reg, page_wanted(type, sym, addend), place))
            put32(out, at + 4, 0x14000000 | (s.addr + off - place) >> 2 & 0x3ffffff)
            put32(out, at + 8, NOP)
          else # adrp x16, page; add x16, x16, #low; br x16
            near, number = @landings[entry]
            to = near.nil? ? target(entry[0]) + entry[1] : near.section.addr + 16 * number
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

    def adrp(reg, address, place)
      v = (address >> 12) - (place >> 12)
      raise Error, "0x#{(address & 0xffffffffffffffff).to_s(16)} is too far from the linker's code at 0x#{(place & 0xffffffffffffffff).to_s(16)}" if v < -0x100000 || v > 0xfffff
      Nfld.adrp(reg, address, place)
    end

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

    def words_in_place? = false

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
          put32(out, base + off, strings.merged_at(addend) + strings_addr)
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

    def write_plt_entry(out, at, entry, slot)
      size = plt_entry_size
      if @bti
        put32(out, at, 0xd503245f) # bti c
        at += 4
        entry += 4
        size -= 4
      end
      write_jump(out, at, entry, slot)
      if @o.pac_plt # (the slot's address is signed, with the slot's own place)
        put32(out, at + 12, 0xd503219f) # autia1716
        put32(out, at + 16, 0xd61f0220) # br x17
        at += 4
        size -= 4
      end
      put32(out, at + 16, NOP) if size > 16
    end

    # adrp x16, slot; ldr x17, [x16, #slot]; add x16, x16, #slot; br x17
    def write_jump(out, at, entry, slot)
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
      from = @bti ? 4 : 0
      put32(out, at, 0xd503245f) if @bti # bti c
      put32(out, at + from, 0xa9bf7bf0) # stp x16, x30, [sp, #-16]!
      write_jump(out, at + from + 4, plt + from + 4, got + 16)
      (from + 20).step(28, 4) { |i| put32(out, at + i, NOP) }
      words = [@dynamic_section.addr, 0, 0]
      rows = []
      @lazies.each_with_index do |sym, n|
        slot = got + 24 + 8 * n
        off = @plt_head + plt_entry_size * sym.plt
        write_plt_entry(out, at + off, plt + off, slot)
        words << plt
        rows << slot << (sym.dyn << 32 | @r_jump) << 0
      end
      out[file_pos(@gotplt_section), 8 * words.size] = words.pack("Q<*")
      out[file_pos(@jump_section), 8 * rows.size] = rows.pack("q<*")
    end

    # DT_AARCH64_BTI_PLT: the PLT has its landings.  DT_AARCH64_VARIANT_PCS: a function called through the PLT keeps more registers than others
    def machine_entries(rows)
      rows << [0x70000001, :number, 0] if @bti && !@plt.empty?
      rows << [0x70000003, :number, 0] if @o.pac_plt && !@plt.empty?
      rows << [0x70000005, :number, 0] if @plt.any? { |sym, _| sym.pcs && preemptible?(sym) }
    end
  end
end
