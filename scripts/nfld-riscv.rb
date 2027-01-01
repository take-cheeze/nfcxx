# riscv64 (docs/notes/nfld.md, "RISC-V"): static executables. What differs from x86-64 is here: R_RISCV_ALIGN, the relocations
# and the PLT entry of an IFUNC.
module Nfld
  class ObjectFile
    # Two things take bytes out of code. The assembler leaves the longest padding an alignment may need (R_RISCV_ALIGN, its bytes
    # in the addend), and the linker takes out what is not needed. And a call of auipc and jalr that reaches its target with one
    # jal loses its second instruction (`calls`: by section number, the relocations that do). How much padding stays depends only
    # on the place in the section, which is aligned at least as much. The section's bytes, its relocations and what refers to a
    # place in it through its section symbol get new values here; the symbols are the linker's to move (riscv_moved).
    # Gives [places, gone, total, bytes, whether the places are in order] by the number of each section that changed.
    def riscv_shrink(calls)
      cuts = {}
      patches = []
      i = 1
      while i < @sections.size
        s = @sections[i]
        i += 1
        next if s.nil? || !s.live || s.rela.nil? || s.flags & SHF_EXEC == 0
        rels = @data.byteslice(s.rela[0], s.rela[1]).unpack("q<*")
        short = calls[i - 1]
        if short.nil?
          k = 0
          k += 3 while k < rels.size && rels[k + 1] & 0xffffffff != 43
          next if k >= rels.size
        end
        patches << s << rels
        cuts[i - 1] = riscv_cut(s, rels, short)
      end
      return cuts if patches.empty?
      riscv_own_data
      numbers = cuts.keys
      n = 0
      while n < patches.size
        s = patches[n]
        rels = patches[n + 1]
        cut = cuts[numbers[n / 2]]
        n += 2
        text = cut[3]
        # (riscv_place for each, without its search: the relocations are in the order of their places, and so are the cuts
        # unless cut[4] says otherwise)
        places = cut[0]
        gone = cut[1]
        low = 0 # the cuts before the relocation's place, and of the last of them: where, what had gone before it, its bytes
        start = 0
        before = 0
        went = 0
        k = 0
        while k < rels.size
          at = rels[k]
          if cut[4]
            if low < places.size && places[low] < at
              low += 1
              low += 1 while low < places.size && places[low] < at
              start = places[low - 1]
              before = low == 1 ? 0 : gone[low - 2]
              went = gone[low - 1] - before
            end
            if low > 0
              inside = at - start
              rels[k] = at - before - (inside < went ? inside : went)
            end
          else
            rels[k] = riscv_place(cut, at)
          end
          rels[k + 1] = rels[k + 1] >> 32 << 32 if rels[k + 1] & 0xffffffff == 43
          k += 3
        end
        s.pos = @data.bytesize
        s.size = text.bytesize
        @data << text
        s.rela = [@data.bytesize, s.rela[1]]
        @data << rels.pack("q<*")
      end
      unpack_symbols
      i = 0
      while i < @nsyms
        cut = cuts[section_index(i, @symtab[3 * i])]
        unless cut.nil?
          value = @symtab[3 * i + 1]
          at = riscv_place(cut, value)
          size = @symtab[3 * i + 2] # (none: a label, as nearly all of them are)
          @symtab[3 * i + 2] = riscv_place(cut, value + size) - at if size != 0
          @symtab[3 * i + 1] = at
        end
        i += 1
      end
      riscv_section_addends(cuts)
      @size = @data.bytesize
      cuts
    end

    # [places, gone, total, the new bytes, whether the places are in order] of a section; its relocations of the calls that
    # become a jal are made that
    def riscv_cut(s, rels, short)
      places = []
      gone = []
      total = 0
      ordered = true
      text = "".b
      from = 0 # (of the old bytes not yet in text)
      last = 0
      k = 0
      while k < rels.size
        off = rels[k]
        raise Unsupported, "#{@name}(#{s.name}): relocations out of order" if off < last
        last = off
        if rels[k + 1] & 0xffffffff == 43
          pad = rels[k + 2]
          align = 2
          align *= 2 while align <= pad
          keep = (total - off) % align
          if keep > pad || keep % 2 != 0 || off + pad > s.size
            raise Error, "#{@name}(#{s.name}): R_RISCV_ALIGN at 0x#{off.to_s(16)} cannot be met"
          end
          s.align = align if s.align < align
          text << @data.byteslice(s.pos + from, off - from)
          text << "\x13\0\0\0".b * (keep / 4)
          text << "\x01\0".b if keep % 4 == 2
          from = off + pad
          if keep < pad
            ordered = false if !places.empty? && off + keep < places[-1]
            places << off + keep
            total += pad - keep
            gone << total
          end
        elsif !short.nil? && short.key?(k)
          what, base, info, addend = short[k]
          text << @data.byteslice(s.pos + from, off - from)
          kept = 0 # (of the instruction, or of the call's two)
          case what
          when :drop
            old = @data.getbyte(s.pos + off) & 3 == 3 ? 4 : 2
            rels[k + 1] = rels[k + 1] >> 32 << 32
          when :base # (the register an address is taken from)
            old = 4
            kept = 4
            text << [@data.byteslice(s.pos + off, 4).unpack1("V") & ~0xf8000 | base << 15].pack("V")
            rels[k + 1] = info
            rels[k + 2] = addend
          when :jal # auipc rs, hi; jalr rd, lo(rs) -> jal rd, target
            old = 8
            kept = 4
            text << [0x6f | riscv_rd(s, off + 4) << 7].pack("V")
            rels[k + 1] = rels[k + 1] >> 32 << 32 | 17
          else # c.j, c.jal
            old = 8
            kept = 2
            text << [what == :cj ? 0xa001 : 0x2001].pack("v")
            rels[k + 1] = rels[k + 1] >> 32 << 32 | 45
          end
          from = off + old
          if kept < old
            ordered = false if !places.empty? && off + kept < places[-1]
            places << off + kept
            total += old - kept
            gone << total
          end
        end
        k += 3
      end
      text << @data.byteslice(s.pos + from, s.size - from)
      [places, gone, total, text, ordered]
    end

    # The register that the instruction of 4 bytes at `at` of s writes
    def riscv_rd(s, at) = (@data.getbyte(s.pos + at) >> 7) | (@data.getbyte(s.pos + at + 1) & 15) << 1

    # Where the byte at `at` went (the search is NfldCodec's: C in the compiled linker, which asks half a million times)
    def riscv_place(cut, at) = NfldCodec.riscv_place(cut[0], cut[1], at)

    # A copy of the object's bytes of its own, that new ones can be added to (a member's are its archive's)
    def riscv_own_data
      back = @base
      @data = @data.byteslice(back, @size)
      @base = 0
      @strtab -= back
      @symtab_at -= back
      @sections.each do |s|
        next if s.nil?
        s.pos -= back
        s.rela = [s.rela[0] - back, s.rela[1]] unless s.rela.nil?
      end
    end

    def riscv_section_addends(cuts)
      @sections.each do |s|
        next if s.nil? || s.rela.nil?
        rels = @data.byteslice(s.rela[0], s.rela[1]).unpack("q<*")
        changed = false
        k = 0
        while k < rels.size
          i = rels[k + 1] >> 32
          w = @symtab[3 * i]
          if w >> 32 & 15 == STT_SECTION && rels[k + 2] > 0
            cut = cuts[section_index(i, w)]
            unless cut.nil?
              rels[k + 2] = riscv_place(cut, rels[k + 2])
              changed = true
            end
          end
          k += 3
        end
        next unless changed
        s.rela = [@data.bytesize, s.rela[1]]
        @data << rels.pack("q<*")
      end
    end
  end

  class Linker
    # The dynamic relocation that stands for each of x86-64's that the linker makes: 64, COPY, GLOB_DAT (64 here), JUMP_SLOT,
    # RELATIVE, DTPMOD64, DTPOFF64, TPOFF64, IRELATIVE
    RISCV_DYNAMIC = { 1 => 2, 5 => 4, 6 => 2, 7 => 5, 8 => 3, 16 => 7, 17 => 9, 18 => 11, 37 => 58 }.freeze

    # With every address known once, what the program's own addresses and distances allow is shortened and the padding is cut;
    # the symbols move with their bytes, and the caller lays out again. Only what the assembler marked with R_RISCV_RELAX is
    # changed, in one pass, as a section's R_RISCV_ALIGN is used up by it:
    #   a call's auipc and jalr     -> c.j, c.jal (rv32) within the output section, else jal
    #   lui %tprel_hi, add %tprel_add -> nothing, the %tprel_lo then from tp: a variable within 2 KiB of it
    #   lui %hi, auipc %pcrel_hi    -> nothing, the %lo then from gp: data within 2 KiB of it, in a program that stays in place
    # What moves apart by a later layout does so by what an alignment rounds: hence the margins. A distance that no longer fits
    # is an error when it is written, not a wrong address.
    def riscv_relax
      moved = {} # by section: its cut
      gp = riscv_relax_gp
      code = 0 # (no call gets longer by more than all the code there is, in whatever sections a script holds)
      @objects.each do |obj|
        obj.sections.each { |s| code += s.size if !s.nil? && s.live && s.flags & SHF_EXEC != 0 }
      end
      riscv_relax_objects(gp, code).each do |found|
        raise found if found.is_a?(StandardError)
        n = 0
        while n < found.size
          moved[found[n]] = found[n + 1]
          n += 2
        end
      end
      @globals.each_value { |sym| riscv_moved(sym.obj, sym, moved) }
      @rels.each do |row| # (a dynamic relocation's addend that is a place in a section)
        sym = row[3]
        next if sym.nil? || sym.type != STT_SECTION || !moved.key?(sym.section)
        row[4] = sym.obj.riscv_place(moved[sym.section], row[4])
      end
    end

    RELAX_APART = 16 # (objects from which several threads pay for themselves)

    # Each object's [section, its cut, ...], or the error that it raised. An object's part writes only what is the object's own
    # (its bytes, its sections, its local symbols) and reads of the others only what no part writes (the sections' addresses,
    # the global symbols, which move afterwards), so the objects are dealt out to threads where the runtime has them
    # (ParallelMap.threads?; processes would keep what they change to themselves).
    def riscv_relax_objects(gp, code)
      jobs = [@o.jobs || Nfld.processors, @objects.size].min
      return @objects.map { |obj| riscv_relax_object(obj, gp, code) } if jobs < 2 || @objects.size < RELAX_APART || !ParallelMap.threads?
      ParallelMap.map(@objects, jobs) { |obj| riscv_relax_object(obj, gp, code) }
    end

    def riscv_relax_object(obj, gp, code)
      actions = {}
      riscv_actions(obj, gp, code, actions) if @o.relax
      found = []
      moved = {}
      obj.riscv_shrink(actions).each do |i, cut|
        found << obj.sections[i] << cut
        moved[obj.sections[i]] = cut
      end
      return found if moved.empty?
      # (the local symbols that something has asked for: few of a file's labels, which come section by section)
      symbols = obj.symbols
      count = obj.first_global < symbols.size ? obj.first_global : symbols.size
      section = nil
      cut = nil
      i = 0
      while i < count
        sym = symbols[i]
        i += 1
        next if sym.nil?
        unless sym.section.equal?(section)
          section = sym.section
          cut = section.nil? ? nil : moved[section]
        end
        riscv_move(obj, sym, cut) unless cut.nil?
      end
      found
    rescue StandardError => e # (raised by the caller, in the objects' order: a part that fails is not run again)
      e
    end

    def riscv_relax_gp
      sym = @globals["__global_pointer$"]
      return nil if !@o.relax || !@o.relax_gp || @o.emit_relocs || @pic || @shared || sym.nil?
      return address(sym) if sym.kind >= WEAK
      @o.scripts.empty? ? riscv_small_data + 0x800 : nil
    end

    def riscv_small_data
      found = nil
      [".sdata", ".sbss", ".data"].each do |name|
        out = @by_name[name]
        found = out if found.nil? && !out.nil? && !out.inputs.empty?
      end
      found.nil? ? @base : found.addr
    end

    def riscv_relaxed?(rels, k) = k + 3 < rels.size && rels[k + 4] & 0xffffffff == 51 && rels[k + 3] == rels[k]

    # What changes in obj's code: by section number, by relocation (its index in the section's), [what, ...]. A lui's symbol
    # changes only if every %hi and %lo of it in the object can, as nothing says which belongs to which.
    def riscv_actions(obj, gp, code, actions)
      luis = [] # [section, relocation, symbol's number, ...]
      kept = {} # (symbols that stay as they are)
      obj.sections.each_with_index do |s, i|
        next if s.nil? || s.out.nil? || !s.live || s.rela.nil? || s.flags & SHF_EXEC == 0
        rels = relocations(s)
        autos = {} # (a %pcrel_hi's place -> its relocation and those of its %pcrel_lo)
        k = 0
        while k < rels.size
          type = rels[k + 1] & 0xffffffff
          case type
          when 18, 19 then riscv_call_action(obj, s, i, rels, k, code, actions) if riscv_relaxed?(rels, k)
          when 23
            sym = obj.symbol(rels[k + 1] >> 32)
            autos[rels[k]] = [k] if riscv_relaxed?(rels, k) && riscv_near_gp?(sym, rels[k + 2], gp)
          when 26, 27, 28, 29, 30, 31, 32
            number = rels[k + 1] >> 32
            sym = obj.symbol(number)
            ok = riscv_relaxed?(rels, k) && (type < 29 ? riscv_near_gp?(sym, rels[k + 2], gp) : riscv_near_tp?(sym, rels[k + 2]))
            tag = 2 * number + (type < 29 ? 0 : 1)
            if ok then luis << s << i << k << tag
            else kept[tag] = true
            end
          end
          k += 3
        end
        riscv_pcrel_actions(obj, s, i, rels, autos, actions) unless autos.empty?
      end
      n = 0
      while n < luis.size
        s = luis[n]
        i = luis[n + 1]
        k = luis[n + 2]
        tag = luis[n + 3]
        n += 4
        next if kept.key?(tag)
        rels = relocations(s)
        type = rels[k + 1] & 0xffffffff
        (actions[i] ||= {})[k] =
          case type
          when 26, 29, 32 then [:drop]
          when 30, 31 then [:base, 4, rels[k + 1], rels[k + 2]] # (tp)
          else [:base, 3, rels[k + 1] >> 32 << 32 | (type == 27 ? 47 : 48), rels[k + 2]] # (gp)
          end
      end
    end

    # The %pcrel_lo that name an auipc's label go to gp with it, when all of them may change
    def riscv_pcrel_actions(obj, s, i, rels, autos, actions)
      k = 0
      while k < rels.size
        type = rels[k + 1] & 0xffffffff
        if type == 24 || type == 25
          label = obj.symbol(rels[k + 1] >> 32)
          list = label.section.equal?(s) ? autos[label.value] : nil
          unless list.nil?
            if riscv_relaxed?(rels, k) then list << k
            else list[0] = nil
            end
          end
        end
        k += 3
      end
      autos.each_value do |list|
        hi = list[0]
        next if hi.nil? || list.size < 2
        found = (actions[i] ||= {})
        found[hi] = [:drop]
        list.drop(1).each do |lo|
          wire = rels[lo + 1] & 0xffffffff == 24 ? 47 : 48
          found[lo] = [:base, 3, rels[hi + 1] >> 32 << 32 | wire, rels[hi + 2]]
        end
      end
    end

    def riscv_call_action(obj, s, i, rels, k, code, actions)
      sym = obj.symbol(rels[k + 1] >> 32)
      return if sym.kind < WEAK && sym.plt < 0
      v = target(sym) + rels[k + 2] - (s.addr + rels[k])
      same = sym.plt < 0 && !sym.section.nil? && sym.section.out == s.out
      rd = obj.riscv_rd(s, rels[k] + 4)
      reach = 0x800 - s.out.align - 4
      if same && obj.elf_flags & 1 == 1 && v > -reach && v < reach && (rd == 0 || (rd == 1 && @rv32))
        (actions[i] ||= {})[k] = [rd == 0 ? :cj : :cjal]
      elsif v > -0xfe000 && v < 0xfe000 && (same || @o.scripts.empty? || v.abs + code < 0xfe000)
        (actions[i] ||= {})[k] = [:jal]
      end
    end

    def riscv_near_gp?(sym, addend, gp)
      return false if gp.nil? || sym.kind < WEAK || sym.plt >= 0 || sym.section.nil? || sym.section.out.nil? || merged?(sym)
      out = sym.section.out
      return false if out.flags & (SHF_WRITE | SHF_ALLOC) != SHF_WRITE | SHF_ALLOC || out.flags & (SHF_EXEC | SHF_TLS) != 0
      v = address(sym) + addend - gp
      margin = out.align > 16 ? out.align : 16
      v >= -0x800 + margin && v < 0x800 - margin
    end

    def riscv_near_tp?(sym, addend)
      return false if @shared || sym.kind < WEAK || sym.section.nil? || sym.section.out.nil? || sym.section.out.flags & SHF_TLS == 0
      v = address(sym) + addend - @tls_start
      v >= -0x800 && v < 0x800
    end

    def riscv_moved(obj, sym, moved)
      cut = sym.section.nil? ? nil : moved[sym.section]
      riscv_move(obj, sym, cut) unless cut.nil?
    end

    def riscv_move(obj, sym, cut)
      at = obj.riscv_place(cut, sym.value)
      sym.size = obj.riscv_place(cut, sym.value + sym.size) - at if sym.size != 0
      sym.value = at
    end

    # What the program needs for a relocation; dyn: the name may be another's when the program runs
    # By type: whether riscv_scan does nothing for a relocation against a symbol that the program defines for itself, that is
    # no IFUNC and that no other module may define (Linker#scan_places): the types it lists as nil, a branch, jump or call,
    # a PCREL_HI20, and an address in a program that stays where it is linked.
    def riscv_quiet
      @riscv_quiet ||= begin
        quiet = Array.new(66, false)
        [24, 25, 27, 28, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 43, 51, 52, 53, 54, 55, 56, 57, 60, 61, 63, 64, 65,
         16, 17, 18, 19, 44, 45, 23].each { |type| quiet[type] = true }
        [1, 26].each { |type| quiet[type] = true } unless @pic
        quiet
      end
    end

    def riscv_scan(obj, s, at, type, sym, addend, dyn)
      if @rv32 && (dyn || sym.type == STT_IFUNC || type == 22)
        raise Unsupported, "rv32: #{type == 22 ? "general-dynamic TLS (compile without -fPIC, or with -ftls-model=local-exec)" : "IFUNC and shared libraries"}: not supported"
      end
      case type
      when 2 then scan_word(obj, s, at, sym, addend, dyn)
      when 16, 17, 18, 19, 44, 45 then need_plt(sym, :addr) if dyn # (branches, jumps and calls)
      when 20 then need_got(sym)
      when 21 then need_gottp(sym)
      when 22 then need_gd(sym) # (__tls_get_addr stays; a static program's pair says module 1)
      when 1, 23, 26 # 32, PCREL_HI20, HI20: the address is in the program
        if dyn then need_address(obj, s, sym, type)
        elsif @pic && type != 23 && moves?(sym) then not_pic(obj, s, sym, type)
        end
      when 29 then not_pic(obj, s, sym, type) if @shared || dyn # (local exec)
      when 62 # TLSDESC_HI20: local exec here, or initial exec for a library's variable
        if @shared
          raise Unsupported, "riscv64: TLS descriptors in a shared library are not supported (compile without -mtls-dialect=desc)"
        end
        need_gottp(sym) if dyn
      when 63, 64, 65 then nil # (they follow the TLSDESC_HI20 that they name)
      when 24, 25, 27, 28, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 43, 51, 52, 53, 54, 55, 56, 57, 60, 61 then nil
      else raise Unsupported, "RISC-V relocation type #{type} against #{sym.name || "a local symbol"} is not supported"
      end
      false
    end

    def riscv_relocate(out, base, s, rels, skip)
      obj = s.obj
      delta = base - s.addr
      i = 3 * skip
      while i < rels.size
        off = rels[i]
        info = rels[i + 1]
        type = info & 0xffffffff
        unless type == 0 || type == 51 || type == 32 || type == 43
          sym = obj.symbol(info >> 32)
          addend = rels[i + 2]
          addend = string_addend(sym, addend) if merged?(sym)
          riscv_apply(out, base + off, s.addr + off, type, sym, addend, s)
        end
        i += 3
      end
      0
    end

    # The kinds that NfldCodec.riscv_relocs applies (nfld-codec.c), by number: those that write nothing whatever the symbol
    # (NONE, TPREL_ADD, ALIGN, RELAX), and 32, 64, BRANCH, JAL, ADD8 to SUB64, RVC_BRANCH, RVC_JUMP, SUB6 to 32_PCREL and
    # SET_ULEB128 (which waits for its SUB_ULEB128)
    RISCV_SILENT = 1 << 0 | 1 << 32 | 1 << 43 | 1 << 51
    RISCV_PLAIN = RISCV_SILENT | 3 << 1 | 3 << 16 | 0xff << 33 | 3 << 44 | 0x3f << 52 | 1 << 60

    # riscv_relocate for the compiled linker, which reads the table where it is (at: the relocation's place in the file) and
    # has the plain ones done in runs by NfldCodec.riscv_relocs: more than two in three of a program's. That function takes a
    # symbol's address from the object's table, which gets it here the first time, when it is what both a jump and a word
    # are to have (riscv_reach, address): the symbol is defined, is no merged string, and has no PLT entry that is not its
    # address. The places of a part of a table are to be in order (in_order).
    def riscv_relocate_words(out, base, s, from, to)
      obj = s.obj
      data = obj.data
      at = s.rela[0] + from
      stop = s.rela[0] + to
      sorted = to - from != s.rela[1]
      order = sorted ? 1 : 0
      last = 0
      addresses = obj.addresses
      addr = s.addr
      while at < stop
        off, info, addend = data.byteslice(at, 24).unpack("q<q<q<")
        type = info & 0xffffffff
        if type < 64 && RISCV_PLAIN >> type & 1 == 1
          known = RISCV_SILENT >> type & 1 == 1 || !addresses[info >> 32].nil?
          unless known
            sym = obj.symbol(info >> 32)
            if (sym.canonical || (sym.kind >= WEAK && sym.plt < 0)) && !merged?(sym)
              addresses[info >> 32] = address(sym)
              known = true
            end
          end
          if known
            got = NfldCodec.riscv_relocs(out, base, data, at, stop, addresses, addr, order, last)
            if got > at
              last = data.byteslice(got - 24, 8).unpack1("q<") if sorted
              at = got
              next
            end
          end
        end
        if sorted
          raise Unsorted if off < last
          last = off
        end
        unless type == 0 || type == 51 || type == 32 || type == 43
          sym = obj.symbol(info >> 32)
          addend = string_addend(sym, addend) if merged?(sym)
          riscv_apply(out, base + off, addr + off, type, sym, addend, s)
        end
        at += 24
      end
    end

    # What a %pcrel_hi (or %got_pcrel_hi) at `place` computes, for it and for the %pcrel_lo that names it
    def riscv_hi(type, sym, addend, place)
      case type
      when 20 then got_slot(sym.got) + addend - place
      when 21 then got_slot(sym.gottp) + addend - place
      when 22 then got_slot(sym.gd) + addend - place
      else riscv_absolute?(sym) ? addend : address(sym) + addend - place
      end
    end

    # A weak name that nothing defines is 0, which a program that moves cannot reach from where it is: its auipc becomes a lui
    def riscv_absolute?(sym) = @pic && sym.kind < WEAK && !sym.canonical && sym.plt < 0

    # The relocations of s that others look for, by their place: a %pcrel_hi, and a uleb128's first half
    def riscv_pairs(s)
      return @riscv_pairs if @riscv_paired.equal?(s)
      rels = relocations(s)
      pairs = {}
      i = 0
      while i < rels.size
        type = rels[i + 1] & 0xffffffff
        pairs[rels[i]] = i if type == 20 || type == 21 || type == 22 || type == 23 || type == 60 || type == 62
        i += 3
      end
      @riscv_paired = s
      @riscv_rels = rels
      @riscv_pairs = pairs
    end

    def riscv_apply(out, at, place, type, sym, addend, s)
      obj = s.obj
      case type
      when 1 then put32(out, at, address(sym) + addend)
      when 2 then put64(out, at, address(sym) + addend)
      when 16 # BRANCH
        v = riscv_reach(sym, addend, place, 0x1000, s, type)
        riscv_bits(out, at, 0x01fff07f, (v >> 12 & 1) << 31 | (v >> 5 & 0x3f) << 25 | (v >> 1 & 15) << 8 | (v >> 11 & 1) << 7)
      when 17 # JAL
        v = riscv_reach(sym, addend, place, 0x100000, s, type)
        riscv_bits(out, at, 0xfff, (v >> 20 & 1) << 31 | (v >> 1 & 0x3ff) << 21 | (v >> 11 & 1) << 20 | (v >> 12 & 0xff) << 12)
      when 18, 19 # CALL, CALL_PLT: auipc and jalr
        v = riscv_reach(sym, addend, place, 0x7ffff800, s, type)
        riscv_u(out, at, v)
        riscv_i(out, at + 4, v)
      when 20, 21, 22, 23 # GOT_HI20, TLS_GOT_HI20, TLS_GD_HI20, PCREL_HI20
        v = riscv_hi(type, sym, addend, place)
        fits(v, -0x80000800, 0x7ffff7ff, obj, s, sym, type)
        riscv_bits(out, at, 0xf80, 0x37) if type == 23 && riscv_absolute?(sym)
        riscv_u(out, at, v)
      when 24, 25 # PCREL_LO12_I, _S: the symbol is the label of the auipc, whose relocation has the target
        pairs = riscv_pairs(s)
        k = sym.section.equal?(s) ? pairs[sym.value] : nil
        raise Error, "#{obj.name}(#{s.name}): a %pcrel_lo without its %pcrel_hi" if k.nil?
        hi = obj.symbol(@riscv_rels[k + 1] >> 32)
        a = @riscv_rels[k + 2]
        a = string_addend(hi, a) if merged?(hi)
        v = riscv_hi(@riscv_rels[k + 1] & 0xffffffff, hi, a, s.addr + sym.value)
        type == 24 ? riscv_i(out, at, v) : riscv_s(out, at, v)
      when 26, 27, 28 # HI20, LO12_I, LO12_S
        v = address(sym) + addend
        if type == 26
          fits(v, -0x80000800, 0x7ffff7ff, obj, s, sym, type)
          riscv_u(out, at, v)
        else
          type == 27 ? riscv_i(out, at, v) : riscv_s(out, at, v)
        end
      when 29 then riscv_u(out, at, tpoff(sym) + addend) # TPREL_HI20
      when 30 then riscv_i(out, at, tpoff(sym) + addend)
      when 31 then riscv_s(out, at, tpoff(sym) + addend)
      when 33, 34, 35, 36, 37, 38, 39, 40 # ADD8..64, SUB8..64
        width = 1 << (type - 33) % 4
        v = address(sym) + addend
        riscv_put(out, at, width, riscv_get(out, at, width) + (type < 37 ? v : -v))
      when 44 # RVC_BRANCH
        v = riscv_reach(sym, addend, place, 0x100, s, type)
        riscv_half(out, at, 0xe383, (v >> 8 & 1) << 12 | (v >> 3 & 3) << 10 | (v >> 6 & 3) << 5 | (v >> 1 & 3) << 3 | (v >> 5 & 1) << 2)
      when 45 # RVC_JUMP
        v = riscv_reach(sym, addend, place, 0x800, s, type)
        riscv_half(out, at, 0xe003, (v >> 11 & 1) << 12 | (v >> 4 & 1) << 11 | (v >> 8 & 3) << 9 | (v >> 10 & 1) << 8 |
                                    (v >> 6 & 1) << 7 | (v >> 7 & 1) << 6 | (v >> 1 & 7) << 3 | (v >> 5 & 1) << 2)
      when 62, 63, 64, 65 then riscv_tlsdesc(out, at, type, sym, addend, place, s)
      when 47, 48 # (nfld's own after riscv_relax: %lo from gp)
        v = address(sym) + addend - address(@globals["__global_pointer$"])
        fits(v, -0x800, 0x7ff, obj, s, sym, type)
        type == 47 ? riscv_i(out, at, v) : riscv_s(out, at, v)
      when 52, 53 # SUB6, SET6: the low six bits of a byte
        old = out.getbyte(at)
        v = address(sym) + addend
        out.setbyte(at, old & 0xc0 | (type == 52 ? (old & 0x3f) - v : v) & 0x3f)
      when 54, 55, 56 then riscv_put(out, at, 1 << type - 54, address(sym) + addend) # SET8, SET16, SET32
      when 57 # 32_PCREL
        v = address(sym) + addend - place
        fits(v, -0x80000000, 0x7fffffff, obj, s, sym, type)
        put32(out, at, v)
      when 60 then nil # SET_ULEB128: with the SUB_ULEB128 after it
      when 61
        k = riscv_pairs(s)[place - s.addr]
        raise Error, "#{obj.name}(#{s.name}): SUB_ULEB128 without SET_ULEB128" if k.nil?
        riscv_uleb(out, at, address(obj.symbol(@riscv_rels[k + 1] >> 32)) + @riscv_rels[k + 2] - address(sym) - addend)
      else
        raise Unsupported, "#{obj.name}(#{s.name}): RISC-V relocation type #{type} is not supported"
      end
    end

    # A TLS descriptor's sequence in a program: auipc (HI20), a load (LOAD_LO12), an addi (ADD_LO12) and the call (CALL),
    # the last three naming the auipc's label. It leaves in a0 the variable's place from the thread pointer:
    # local exec     nop, nop, lui a0, %tprel_hi,  addi a0, a0, %tprel_lo
    # initial exec   auipc, ld of the GOT slot, nop,  addi a0, (the call's register), 0
    def riscv_tlsdesc(out, at, type, sym, addend, place, s)
      if type == 62
        if sym.gottp < 0 then riscv_put(out, at, 4, 0x13)
        else riscv_u(out, at, got_slot(sym.gottp) + addend - place)
        end
        return
      end
      k = sym.section.equal?(s) ? riscv_pairs(s)[sym.value] : nil
      raise Error, "#{s.obj.name}(#{s.name}): a TLS descriptor's sequence without its %tlsdesc_hi" if k.nil?
      hi = s.obj.symbol(@riscv_rels[k + 1] >> 32)
      a = @riscv_rels[k + 2]
      if hi.gottp < 0
        v = tpoff(hi) + a
        case type
        when 63 then riscv_put(out, at, 4, 0x13)
        when 64 then riscv_put(out, at, 4, 0x537 | (v + 0x800 >> 12 & 0xfffff) << 12) # lui a0
        else riscv_put(out, at, 4, 0x50513 | (v & 0xfff) << 20) # addi a0, a0
        end
      else
        case type
        when 63 then riscv_i(out, at, got_slot(hi.gottp) + a - (s.addr + sym.value))
        when 64 then riscv_put(out, at, 4, 0x13)
        else riscv_put(out, at, 4, 0x513 | (riscv_get(out, at, 4) >> 15 & 31) << 15) # addi a0, rs1 of the jalr, 0
        end
      end
    end

    # A jump's distance, within +-limit
    def riscv_reach(sym, addend, place, limit, s, type)
      return 0 if sym.kind < WEAK && sym.plt < 0 # (a weak name that nothing defines, behind a test: it stays here)
      v = target(sym) + addend - place
      fits(v, -limit, limit - 1, s.obj, s, sym, type)
      v
    end

    def riscv_get(out, at, width)
      v = 0
      k = width
      while k > 0
        k -= 1
        v = v << 8 | out.getbyte(at + k)
      end
      v
    end

    def riscv_put(out, at, width, v)
      k = 0
      while k < width
        out.setbyte(at + k, v >> 8 * k & 255)
        k += 1
      end
    end

    # An instruction keeps the bits of `keep` and takes `bits`
    def riscv_bits(out, at, keep, bits) = put32(out, at, out.byteslice(at, 4).unpack1("V") & keep | bits)
    def riscv_half(out, at, keep, bits) = riscv_put(out, at, 2, riscv_get(out, at, 2) & keep | bits)
    def riscv_u(out, at, v) = riscv_bits(out, at, 0xfff, (v + 0x800 >> 12 & 0xfffff) << 12)
    def riscv_i(out, at, v) = riscv_bits(out, at, 0xfffff, (v & 0xfff) << 20)
    def riscv_s(out, at, v) = riscv_bits(out, at, 0x01fff07f, (v >> 5 & 0x7f) << 25 | (v & 31) << 7)

    # A uleb128 written in the bytes the assembler left for it
    def riscv_uleb(out, at, v)
      loop do
        more = out.getbyte(at) & 0x80
        out.setbyte(at, v & 0x7f | more)
        break if more == 0
        v >>= 7
        at += 1
      end
    end

    # auipc t3, %pcrel_hi(slot); ld t3, %pcrel_lo(slot)(t3); jalr t1, t3; nop
    def riscv_plt_entry(out, at, distance)
      riscv_put(out, at, 4, 0x00000e17)
      riscv_put(out, at + 4, 4, 0x000e3e03)
      riscv_put(out, at + 8, 4, 0x000e0367)
      riscv_put(out, at + 12, 4, 0x00000013)
      riscv_u(out, at, distance)
      riscv_i(out, at + 4, distance)
    end
  end
end
