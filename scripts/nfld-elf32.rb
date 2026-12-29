# frozen_string_literal: true

# rv32 (ELF32 RISC-V) for static programs (docs/notes/nfld.md). The linker is one of 64 bits: an rv32 object is widened to
# ELF64 as it is read, linked as riscv64's are, and the output narrowed. Relocations have the same numbers and instructions
# the same fields; a GOT slot stays 8 bytes, of which lw reads the low word. What would have the program read a structure
# of the linker's own with 64-bit fields (dynamic linking, IRELATIVE, a __tls_get_addr pair) is refused.
module Nfld
  module Elf32
    ELF64_HEAD = "\x7fELF\x02\x01\x01".b

    def self.object?(data, base, size)
      size >= 52 && data.byteslice(base, 6) == "\x7fELF\x01\x01".b && data.getbyte(base + 18) == RISCV && data.getbyte(base + 19) == 0
    end

    # The object at [base, base + size) of data as an ELF64 one of the same sections, in the same order
    def self.widen(name, data, base, size)
      shoff = data.byteslice(base + 32, 4).unpack1("V")
      num, strings = data.byteslice(base + 48, 4).unpack("vv")
      if shoff != 0 && shoff + 40 <= size
        num = data.byteslice(base + shoff + 20, 4).unpack1("V") if num == 0
        strings = data.byteslice(base + shoff + 24, 4).unpack1("V") if strings == SHN_XINDEX
      end
      raise Error, "#{name}: its sections are outside the file" if num == 0 || shoff + 40 * num > size
      heads = data.byteslice(base + shoff, 40 * num).unpack("V*") # ten words a section
      out = "\0".b * 64
      wide = []
      i = 0
      while i < num
        h = 10 * i
        type = heads[h + 1]
        flags = heads[h + 2]
        pos = heads[h + 4]
        bytes = heads[h + 5]
        entsize = heads[h + 9]
        align = heads[h + 8]
        if type != SHT_NOBITS && type != 0
          raise Error, "#{name}: section #{i} is outside the file" if pos + bytes > size
          text = data.byteslice(base + pos, bytes)
          if type == 2 # (symbols: name, value, size, info, other, section)
            text = symbols(text)
            entsize = 24
            align = 8
          elsif type == SHT_RELA # (place, symbol and type, addend)
            text = relocations(text)
            entsize = 24
            align = 8
          elsif flags & SHF_COMPRESSED != 0
            kind, length, alignment = text.unpack("V3")
            text = [kind, 0, length, alignment].pack("VVQ<Q<") + text.byteslice(12, bytes - 12)
          end
          out << "\0".b * (-out.bytesize & 7)
          pos = out.bytesize
          bytes = text.bytesize
          out << text
        end
        # (section 0's size and link stand for a number of sections that the header has no room for)
        wide << [heads[h], type, flags, heads[h + 3], pos, bytes, heads[h + 6], heads[h + 7], align, entsize].pack("VVQ<Q<Q<Q<VVQ<Q<")
        i += 1
      end
      out << "\0".b * (-out.bytesize & 7)
      place = out.bytesize
      wide.each { |head| out << head }
      out[0, 64] = ELF64_HEAD + "\0".b * 9 +
                   [data.byteslice(base + 16, 2).unpack1("v"), RISCV, 1, 0, 0, place, data.byteslice(base + 36, 4).unpack1("V"), 64, 0, 0, 64,
                    num < 0xff00 ? num : 0, strings < 0xff00 ? strings : SHN_XINDEX].pack("vvVQ<Q<Q<Vvvvvvv")
      out
    end

    def self.symbols(text)
      words = text.unpack("V*")
      wide = "".b
      i = 0
      while i < words.size
        wide << [words[i], words[i + 3] & 0xffff, words[i + 3] >> 16, words[i + 1], words[i + 2]].pack("VvvQ<Q<")
        i += 4
      end
      wide
    end

    def self.relocations(text)
      words = text.unpack("V*")
      wide = []
      i = 0
      while i < words.size
        addend = words[i + 2]
        addend -= 0x100000000 if addend >= 0x80000000
        wide << words[i] << ((words[i + 1] >> 8) << 32 | words[i + 1] & 0xff) << addend
        i += 3
      end
      wide.pack("q<*")
    end

    def self.word(v, what)
      raise Error, "rv32: #{what} does not fit in 32 bits (0x#{v.to_s(16)})" if v >> 32 != 0 && v >> 31 != 0x1ffffffff
      v & 0xffffffff
    end

    # A finished ELF64 program, in place: its header, program headers, symbol tables and section headers become ELF32's,
    # each no longer than what it replaces; what the program loads keeps its place
    def self.narrow(path)
      out = File.binread(path)
      _, _, _, entry, phoff, shoff, flags, _, _, phnum, _, shnum, strings = out.byteslice(16, 48).unpack("vvVQ<Q<Q<Vvvvvvv")
      raise Unsupported, "rv32: too many sections" if shnum == 0 || strings == SHN_XINDEX

      programs = "".b
      phnum.times do |i|
        type, access, at, vaddr, paddr, filesz, memsz, align = out.byteslice(phoff + 56 * i, 56).unpack("VVQ<Q<Q<Q<Q<Q<")
        if type == 6 # (PT_PHDR: the program headers themselves)
          at = 52
          vaddr = paddr = vaddr - 12
          filesz = memsz = 32 * phnum
          align = 4
        end
        programs << [type, at, word(vaddr, "an address"), word(paddr, "an address"), filesz, memsz, access, align].pack("V8")
      end

      heads = "".b
      shnum.times do |i|
        name, type, access, addr, at, size, link, info, align, entsize = out.byteslice(shoff + 64 * i, 64).unpack("VVQ<Q<Q<Q<VVQ<Q<")
        if type == 2 # (.symtab)
          table = "".b
          (size / 24).times do |k|
            what, other, value, length = out.byteslice(at + 24 * k, 24).unpack("VVQ<Q<") # (other: info, other and section)
            table << [what, word(value, "a symbol's value"), word(length, "a symbol's size"), other].pack("V4")
          end
          out[at, table.bytesize] = table
          size = table.bytesize
          entsize = 16
          align = 4
        end
        heads << [name, type, access, word(addr, "a section's address"), at, size, link, info, align, entsize].pack("V10")
      end

      head = "\x7fELF\x01\x01\x01".b + out.byteslice(7, 9) +
             [2, RISCV, 1, word(entry, "the entry"), 52, shoff, flags, 52, 32, phnum, 40, shnum, strings].pack("vvVVVVVvvvvvv")
      out[0, 64 + 56 * phnum] = head + programs + "\0".b * (64 + 56 * phnum - 52 - programs.bytesize)
      out[shoff, 64 * shnum] = heads + "\0".b * (24 * shnum)
      out = out.byteslice(0, shoff + 40 * shnum) if shoff + 64 * shnum == out.bytesize
      File.binwrite(path, out)
    end
  end
end
