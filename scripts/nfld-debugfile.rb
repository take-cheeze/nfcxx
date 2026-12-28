# frozen_string_literal: true
# nfld's --separate-debug-file (docs/notes/nfld.md): the output, once written, is split as mold lays it out. The program loses the
# debug sections and the symbol table and names the debug file in .gnu_debuglink; the debug file has every section, those of the
# program as NOBITS (but for the notes, so that the build ID is in both).
module Nfld
  class Options
    attr_accessor :debug_file # nil, "" (the output's name and .dbg) or the file's name
  end

  def self.check_debug_file(o)
    return if o.debug_file.nil?
    if o.relocatable || o.binary || o.emit_relocs
      raise Unsupported, "--separate-debug-file with -r, --oformat=binary or --emit-relocs: not supported"
    end
  end

  # The CRC of zlib, which .gnu_debuglink holds
  def self.crc32(data)
    table = Array.new(256) do |n|
      8.times { n = n & 1 == 0 ? n >> 1 : 0xedb88320 ^ n >> 1 }
      n
    end
    crc = 0xffffffff
    i = 0
    size = data.bytesize
    while i < size
      crc = table[(crc ^ data.getbyte(i)) & 255] ^ crc >> 8
      i += 1
    end
    crc ^ 0xffffffff
  end

  # A section header's ten numbers: name, type, flags, address, offset, size, link, info, alignment, entry size
  SHDR = "VVQ<Q<Q<Q<VVQ<Q<"

  # Puts a section's bytes at the end of `out`, and says where.
  def self.append_section(out, data, align)
    out << "\0".b * (-out.bytesize % (align > 1 ? align : 1))
    at = out.bytesize
    out << data
    at
  end

  def self.finish_elf(out, sections, shstrndx)
    out << "\0".b * (-out.bytesize % 8)
    out[40, 8] = [out.bytesize].pack("Q<")
    out[60, 4] = [sections.size, shstrndx].pack("vv")
    sections.each { |s| out << s.pack(SHDR) }
    out
  end

  def self.split_debug(o)
    return if o.debug_file.nil? || !File.file?(o.out)
    path = o.debug_file.empty? ? "#{o.out}.dbg" : o.debug_file
    raise Error, "--separate-debug-file: #{path} is the output" if File.expand_path(path) == File.expand_path(o.out)
    file = File.binread(o.out)
    shoff = file.byteslice(40, 8).unpack1("Q<")
    shnum, shstrndx = file.byteslice(60, 4).unpack("vv")
    raise Unsupported, "--separate-debug-file with more than 65279 sections: not supported" if shnum == 0
    sections = Array.new(shnum) { |i| file.byteslice(shoff + 64 * i, 64).unpack(SHDR) }
    debug = debug_part(file, sections, shstrndx)
    File.binwrite(path, debug)
    File.binwrite(o.out, program_part(file, sections, shstrndx, File.basename(path), crc32(debug)))
  end

  def self.debug_part(file, sections, shstrndx)
    phoff = file.byteslice(32, 8).unpack1("Q<")
    phnum = file.byteslice(56, 2).unpack1("v")
    # what stays where it is: the headers and the notes
    kept = phoff + 56 * phnum
    sections.each do |s|
      kept = s[4] + s[5] if s[1] == 7 && s[2] & SHF_ALLOC != 0 && s[4] + s[5] > kept
    end
    out = file.byteslice(0, kept)
    phnum.times do |i|
      row = file.byteslice(phoff + 56 * i, 56).unpack("VVQ<Q<Q<Q<Q<Q<")
      stop = row[2] + row[5] < kept ? row[2] + row[5] : kept
      row[2] = kept if row[2] > kept
      row[5] = stop > row[2] ? stop - row[2] : 0
      out[phoff + 56 * i, 56] = row.pack("VVQ<Q<Q<Q<Q<Q<")
    end
    rows = sections.each_with_index.map do |s, i|
      row = s.dup
      if i == 0 || (s[1] == 7 && s[2] & SHF_ALLOC != 0) then nil
      elsif s[2] & SHF_ALLOC != 0
        row[1] = SHT_NOBITS
        row[4] = kept
      else
        row[4] = append_section(out, file.byteslice(s[4], s[5]), s[8])
      end
      row
    end
    finish_elf(out, rows, shstrndx)
  end

  def self.program_part(file, sections, shstrndx, link_name, crc)
    phoff = file.byteslice(32, 8).unpack1("Q<")
    phnum = file.byteslice(56, 2).unpack1("v")
    shstr = file.byteslice(sections[shstrndx][4], sections[shstrndx][5])
    head = phoff + 56 * phnum
    phnum.times do |i|
      offset, filesz = file.byteslice(phoff + 56 * i + 8, 32).unpack("Q<x16Q<")
      head = offset + filesz if offset + filesz > head
    end
    numbers = {} # a section's number: the one it has in the program
    kept = []
    sections.each_with_index do |s, i|
      name = shstr.byteslice(s[0], shstr.index("\0", s[0]) - s[0])
      if i != 0 && s[2] & SHF_ALLOC == 0
        next if i == shstrndx || s[1] == 2 || s[1] == 18 || name == ".strtab" ||
                name.start_with?(".debug", ".zdebug", ".gdb_index", ".stab", ".line", ".gnu_debuglink")
      elsif s[1] != SHT_NOBITS && s[4] + s[5] > head
        head = s[4] + s[5]
      end
      numbers[i] = kept.size
      kept << s.dup
    end
    out = file.byteslice(0, head)
    kept.each do |s|
      s[6] = numbers[s[6]] || 0
      s[7] = numbers[s[7]] || 0 if s[1] == SHT_RELA || s[2] & 0x40 != 0 # (SHF_INFO_LINK)
      next renumber_symbols(out, s, numbers) if s[1] == 11 # .dynsym
      s[4] = append_section(out, file.byteslice(s[4], s[5]), s[8]) if s[2] & SHF_ALLOC == 0 && s[1] != 0
    end
    names = shstr + ".gnu_debuglink\0".b
    link = link_name.b + "\0".b
    link << "\0".b * (-link.bytesize % 4) << [crc].pack("V")
    kept << [shstr.bytesize, SHT_PROGBITS, 0, 0, append_section(out, link, 4), link.bytesize, 0, 0, 4, 0]
    name_at = names.index(".shstrtab\0")
    kept << [name_at, 3, 0, 0, append_section(out, names, 1), names.bytesize, 0, 0, 1, 0]
    finish_elf(out, kept, kept.size - 1)
  end

  # The dynamic symbols' sections, by their new numbers
  def self.renumber_symbols(out, s, numbers)
    at = s[4]
    stop = at + s[5]
    while at < stop
      shndx = out.byteslice(at + 6, 2).unpack1("v")
      out[at + 6, 2] = [numbers[shndx]].pack("v") if shndx != 0 && shndx < 0xff00 && numbers[shndx] != shndx
      at += 24
    end
  end
end
