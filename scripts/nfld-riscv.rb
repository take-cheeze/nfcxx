# riscv64 (docs/notes/nfld.md, "RISC-V"): static executables. What differs from x86-64 is here: R_RISCV_ALIGN, the relocations
# and the PLT entry of an IFUNC.
module Nfld
  class ObjectFile
    # The assembler leaves the longest padding an alignment may need (R_RISCV_ALIGN, its bytes in the addend), and the linker
    # takes out what is not needed. How much that is depends only on the place in the section, which is aligned at least as much,
    # so it is done as the object is read: the section's bytes, its relocations, its symbols and what refers to a place in it
    # through its section symbol get new values, and nothing after this knows about it.
    def riscv_align
      cuts = {} # by section number: [the places bytes went from, how many went before the next one, and in all]
      patches = []
      i = 1
      while i < @sections.size
        s = @sections[i]
        i += 1
        next if s.nil? || s.rela.nil? || s.flags & SHF_EXEC == 0
        rels = @data.byteslice(s.rela[0], s.rela[1]).unpack("q<*")
        k = 0
        k += 3 while k < rels.size && rels[k + 1] & 0xffffffff != 43
        next if k >= rels.size
        patches << s << rels
        cuts[i - 1] = riscv_cut(s, rels)
      end
      return if patches.empty?
      riscv_own_data
      n = 0
      while n < patches.size
        s = patches[n]
        rels = patches[n + 1]
        n += 2
        cut = cuts[@sections.index { |x| x.equal?(s) }]
        text = cut[3]
        k = 0
        while k < rels.size
          rels[k] = riscv_place(cut, rels[k])
          rels[k + 1] = rels[k + 1] >> 32 << 32 if rels[k + 1] & 0xffffffff == 43
          k += 3
        end
        s.pos = @data.bytesize
        s.size = text.bytesize
        @data << text
        s.rela = [@data.bytesize, s.rela[1]]
        @data << rels.pack("q<*")
      end
      i = 0
      while i < @nsyms
        cut = cuts[section_index(i, @symtab[3 * i])]
        unless cut.nil?
          value = @symtab[3 * i + 1]
          at = riscv_place(cut, value)
          @symtab[3 * i + 2] = riscv_place(cut, value + @symtab[3 * i + 2]) - at
          @symtab[3 * i + 1] = at
        end
        i += 1
      end
      riscv_section_addends(cuts)
      @size = @data.bytesize
    end

    # [places, gone, total, the new bytes] of a section
    def riscv_cut(s, rels)
      places = []
      gone = []
      total = 0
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
            places << off + keep
            total += pad - keep
            gone << total
          end
        end
        k += 3
      end
      text << @data.byteslice(s.pos + from, s.size - from)
      [places, gone, total, text]
    end

    # Where the byte at `at` went
    def riscv_place(cut, at)
      places = cut[0]
      low = 0
      high = places.size
      while low < high # (the first cut at or behind it)
        mid = (low + high) / 2
        if places[mid] < at then low = mid + 1
        else high = mid
        end
      end
      return at if low == 0
      before = low == 1 ? 0 : cut[1][low - 2]
      went = cut[1][low - 1] - before
      inside = at - places[low - 1]
      at - before - (inside < went ? inside : went)
    end

    # A copy of the object's bytes of its own, that new ones can be added to (a member's are its archive's)
    def riscv_own_data
      back = @base
      @data = @data.byteslice(back, @size)
      @base = 0
      @strtab -= back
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

    # What the program needs for a relocation; dyn: the name may be another's when the program runs
    def riscv_scan(obj, s, at, type, sym, addend, dyn)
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
        pairs[rels[i]] = i if type == 20 || type == 21 || type == 22 || type == 23 || type == 60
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
    def riscv_bits(out, at, keep, bits) = riscv_put(out, at, 4, riscv_get(out, at, 4) & keep | bits)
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
