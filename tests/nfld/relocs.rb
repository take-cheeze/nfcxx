# frozen_string_literal: true
# Checks the relocations of an --emit-relocs output against its bytes: each absolute one and each PC-relative one that does not go
# through a table (PLT, GOT) says what is at its place.   ruby tests/nfld/relocs.rb FILE
file = File.binread(ARGV[0])
shoff = file.byteslice(40, 8).unpack1("Q<")
count = file.byteslice(60, 2).unpack1("v")
shstrndx = file.byteslice(62, 2).unpack1("v")
heads = (0...count).map { |i| file.byteslice(shoff + 64 * i, 64).unpack("VVQ<Q<Q<Q<VVQ<Q<") }
name = ->(table, at) { file.byteslice(heads[table][4] + at, 512).unpack1("Z*") }
checked = 0
wrong = []
tables = 0
heads.each do |head|
  # (the dynamic linker's tables are loaded; the emitted ones are not)
  next unless head[1] == 4 && head[2] & 2 == 0
  tables += 1
  symtab = heads[head[6]]
  of = heads[head[7]]
  abort "#{name.(shstrndx, head[0])}: not for a section" unless head[2] & 0x40 != 0 && symtab[1] == 2
  compressed = of[2] & 0x800 != 0
  file.byteslice(head[4], head[5]).unpack("Q<Q<q<").each_slice(3) do |off, info, addend|
    type = info & 0xffffffff
    number = info >> 32
    abort "symbol #{number} is not in the table" if number * 24 >= symtab[5]
    str, sinfo, _, shndx, value, = file.byteslice(symtab[4] + 24 * number, 24).unpack("VCCvQ<Q<")
    abort "#{off.to_s(16)} is not in #{name.(shstrndx, of[0])}" if !compressed && (off < of[3] || off >= of[3] + of[5])
    next if compressed || of[1] == 8 || shndx == 0 || sinfo & 15 == 6 || sinfo & 15 == 10 # (no address: TLS, IFUNC, dynamic)
    want, size = case type
                 when 1 then [value + addend, 8]
                 when 10, 11 then [value + addend, 4]
                 when 2, 4 then [value + addend - off, 4]
                 end
    next if want.nil?
    got = file.byteslice(of[4] + off - of[3], size)
    checked += 1
    next if got == (size == 8 ? [want].pack("Q<") : [want].pack("V"))
    wrong << "#{name.(shstrndx, of[0])}+#{(off - of[3]).to_s(16)} type #{type} #{name.(symtab[6], str)}#{format("%+d", addend)}: " \
             "#{got.unpack1("H*")}, not #{want.to_s(16)}"
  end
end
abort "no relocations" if tables == 0 || checked == 0
abort "#{wrong.size} of #{checked} are not what the bytes say\n#{wrong.first(8).join("\n")}" unless wrong.empty?
puts "ok"
