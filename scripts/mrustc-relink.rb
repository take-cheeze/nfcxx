# frozen_string_literal: true
# The link of an edit without a linker (docs/notes/mrustc-speed.md, "The link of an edit"). A program of the Rust route is
# one object of tens of kilobytes and the library's crates, megabytes that no edit changes. The base is those crates linked
# once with a hole: an object that reserves room in each section and table for a program's object, and has the symbols the
# crates take from the program. An edit's program is a copy of the base with the object written into the hole.
#
# MrustcRelink#link returns true, or a String that says why the linker has to do it: a relocation, a section or a
# symbol that the hole has no place for, no room, or no base. Anything not known to be the linker's result is such a case.
#
# As a program it makes the base:  ruby mrustc-relink.rb BASE_DIR OBJECT CRATES CC-ARGUMENT...
require "digest"
require "fileutils"
require "zlib"

class MrustcRelink
  # Bits of ELF64 little endian for x86-64.
  class Elf
    Section = Struct.new(:index, :name, :type, :flags, :addr, :off, :size, :link, :info, :align, :entsize)
    Symbol = Struct.new(:name, :info, :other, :shndx, :value, :size, :name_off) do
      def bind = info >> 4
      def type = info & 15
    end
    attr_reader :data, :sections

    def initialize(data)
      @data = data
      raise ArgumentError, "not an x86-64 ELF file" unless data.start_with?("\x7fELF\x02\x01".b) && data.unpack1("S<", offset: 18) == 62

      shoff = data.unpack1("Q<", offset: 40)
      count, names = data.unpack("S<S<", offset: 60)
      raise ArgumentError, "no section table" if shoff.zero? || count.zero?

      raw = Array.new(count) { |i| data.unpack("L<L<Q<Q<Q<Q<L<L<Q<Q<", offset: shoff + 64 * i) }
      strings = raw[names][4]
      @sections = raw.each_with_index.map { |f, i| Section.new(i, cstr(strings + f[0]), *f.drop(1)) }
    end

    def type = @data.unpack1("S<", offset: 16)
    def cstr(off) = @data.byteslice(off, @data.index("\0", off) - off)
    def section(name) = @sections.find { |s| s.name == name }
    def bytes(sec) = @data.byteslice(sec.off, sec.size)

    # (globals: without the local ones, which come first)
    def symbols(name = ".symtab", globals: false)
      sec = section(name) or return []
      strings = @sections[sec.link].off
      skip = globals ? sec.info : 0
      count = sec.size / 24 - skip
      f = @data.unpack("L<CCS<Q<Q<" * count, offset: sec.off + 24 * skip)
      Array.new(count) do |i|
        o = i * 6
        Symbol.new(cstr(strings + f[o]), f[o + 1], f[o + 2], f[o + 3], f[o + 4], f[o + 5], f[o])
      end
    end

    # [offset, type, symbol, addend] of each
    def relocations(sec)
      @data.unpack("Q<L<L<q<" * (sec.size / 24), offset: sec.off).each_slice(4).to_a
    end
  end

  LOCAL = 0
  WEAK = 2
  FUNC = 2
  TLS = 6
  UNDEF = 0
  R_64 = 1
  R_PC32 = 2
  R_GLOB_DAT = 6
  R_JUMP_SLOT = 7
  R_RELATIVE = 8
  R_PLT32 = 4
  OBJECT = 0
  FUNCTION = 1
  SHARED = 2
  SEVERAL = 3
  THUNK = 16
  FORMAT = "relink-1"
  PLACED = %w[.text .rodata .data .bss .eh_frame].freeze
  KNOWN = (PLACED + %w[.tbss .symtab .strtab .shstrtab .note.GNU-stack .rela.text .rela.data .rela.eh_frame] + [""]).freeze

  class << self
    def align(n, to) = (n + to - 1) / to * to

    def stamp(path)
      st = File.stat(path)
      [path, st.ino, st.size, st.mtime.to_r, st.ctime.to_r]
    rescue SystemCallError
      [path]
    end

    def executable(name)
      return name if name.include?("/")

      ENV["PATH"].to_s.split(":").map { |d| File.join(d, name) }.find { |p| File.file?(p) && File.executable?(p) } || name
    end

    # The base's file: one for a command, whose tools and environment are in the name.
    def base_path(dir, crates, cc)
      ld = cc.grep(/\A-fuse-ld=/).map { |a| "ld.#{a.split("=", 2)[1]}" }
      tools = ["cc", *ld, "ld"].map { |t| stamp(executable(t)) }
      env = %w[LIBRARY_PATH COMPILER_PATH GCC_EXEC_PREFIX LD_RUN_PATH].map { |n| ENV[n] }
      File.join(dir, Digest::SHA256.hexdigest([FORMAT, stamp(File.realpath(__FILE__)), RUBY_VERSION, crates, cc, tools, env].inspect))
    end

    # The base's index, or a String: why there is none.
    def read_index(path)
      return "no base" unless File.file?(path)

      index = File.open(path, "rb") do |f|
        size = f.size
        next "a damaged base" if size < 16

        f.seek(-16, IO::SEEK_END)
        length, sum = f.read(16).unpack("Q<Q<")
        next "a damaged base" if length + 16 > size

        f.seek(-16 - length, IO::SEEK_END)
        body = f.read(length)
        Zlib.crc32(body) == sum ? Marshal.load(body) : "a damaged base"
      end
      return index if index.is_a?(String)
      return "a base of other files" unless index[:inputs].all? { |s| stamp(s[0]) == s }

      index[:refused] || index
    end

    # A name of the base: [address, OBJECT, FUNCTION or, with no address, SHARED (one of the shared
    # libraries') or SEVERAL (of more than one symbol, or a thread local)], or nil.
    def lookup(index, name)
      names = index[:names]
      at = index[:name_at]
      found = (0...index[:count]).bsearch do |i|
        from = at.unpack1("L<", offset: 4 * i)
        name <=> names.byteslice(from, at.unpack1("L<", offset: 4 * i + 4) - from)
      end
      found && [index[:name_values].unpack1("Q<", offset: 9 * found), index[:name_values].getbyte(9 * found + 8)]
    end

    # What the object gives and needs, checked: a String for one that the hole cannot take.
    def check_object(elf)
      return "not an object" unless elf.type == 1

      seen = {}
      elf.sections.each do |s|
        return "a section #{s.name}" unless KNOWN.include?(s.name)
        return "two sections #{s.name}" if seen[s.name]
        return "a section aligned to #{s.align}" if s.align > 64

        seen[s.name] = true
      end
      stack = elf.section(".note.GNU-stack")
      return "an executable stack" unless stack && stack.flags & 4 == 0

      nil
    end

    # The hole's contents for the object: [[file offset, bytes]...].
    def fill(index, elf)
      refuse = ->(why) { throw :refuse, why }
      room = index[:room]
      iface = index[:interface]
      symbols = elf.symbols

      # where each section goes
      base = {}
      PLACED.each do |name|
        sec = elf.section(name)
        next unless sec && sec.size.positive?

        place = room[name]
        refuse.call("#{name} of #{sec.size} bytes") if sec.size > place[:size]
        base[sec.index] = place[:addr]
      end
      text = elf.section(".text")
      text_place = room[".text"]
      stubs_at = align(text ? text.size : 0, 16)
      stubs = +"".b
      stub_of = {}

      # the names: a symbol's address, by its number
      defined = {}
      symbols.each do |s|
        next if s.shndx == UNDEF || s.bind == LOCAL

        defined[s.name] = s
        next if iface.key?(s.name)

        # A name of the program's that a crate or a shared library has as well is the linker's to settle, but for the crates'
        # weak ones: instances that both have.
        _, kind = lookup(index, s.name)
        refuse.call("a library's name #{s.name}") if kind == SHARED
        refuse.call("a second definition of #{s.name}") if kind && s.bind != WEAK
        refuse.call("a thread local #{s.name}") if s.type == TLS
      end
      iface.each do |name, (_, kind, size)|
        s = defined[name] or refuse.call("no #{name}")
        sec = s.shndx < 0xff00 ? elf.sections[s.shndx].name : ""
        ok = kind == :text ? sec == ".text" : sec == (kind == :tls ? ".tbss" : ".bss") && s.size == size
        refuse.call("another kind of #{name}") unless ok
      end
      tbss = elf.section(".tbss")
      if tbss && tbss.size.positive? && symbols.any? { |s| s.shndx == tbss.index && s.type != 3 && !iface.key?(s.name) }
        refuse.call("a thread local")
      end

      own = lambda do |s|
        refuse.call("a symbol of section #{s.shndx}") unless base[s.shndx]
        base[s.shndx] + s.value
      end
      address = Array.new(symbols.size)
      resolve = lambda do |n, type|
        address[n] ||= begin
          s = symbols[n]
          if s.shndx != UNDEF
            given = s.bind == LOCAL ? nil : iface[s.name]
            if given && given[1] != :text
              refuse.call("a thread local #{s.name}") if given[1] == :tls
              given[0]
            elsif s.bind == WEAK && elf.sections[s.shndx].name != ".text" && (known = lookup(index, s.name))
              refuse.call("another kind of #{s.name}") unless known[1] == OBJECT
              known[0]   # (data that a crate has too is one object, the crate's)
            else
              own.call(s)
            end
          elsif (known = lookup(index, s.name)) && known[1] != SHARED
            refuse.call("several #{s.name}") if known[1] == SEVERAL
            known[0]
          elsif (slot, function = index[:dynamic][s.name]) && slot
            refuse.call("the address of #{s.name}") unless function || type == R_PLT32
            stub_of[s.name] ||= begin
              at = text_place[:addr] + stubs_at + stubs.bytesize
              stubs << ["\xff\x25".b, slot - at - 6].pack("a2l<") << "\xcc\xcc".b
              at
            end
          else
            refuse.call("no #{s.name}")
          end
        end
      end

      relative = []
      contents = {}
      %w[.text .rodata .data .eh_frame].each { |n| (s = elf.section(n)) && s.size.positive? && contents[n] = elf.bytes(s) }
      %w[.text .data .eh_frame].each do |name|
        rel = elf.section(".rela#{name}") or next
        at = room[name][:addr]
        bytes = contents[name]
        elf.relocations(rel).each do |off, type, sym, addend|
          case type
          when R_PC32, R_PLT32
            value = resolve.call(sym, type) + addend - at - off
            refuse.call("a distance of #{value}") unless value.between?(-0x8000_0000, 0x7fff_ffff)
            bytes[off, 4] = [value].pack("l<")
          when R_64
            refuse.call("an address in #{name}") unless name == ".data"
            relative << [at + off, resolve.call(sym, type) + addend]
          else
            refuse.call("a relocation of type #{type}")
          end
        end
      end

      patches = []
      code = (contents[".text"] || "".b)
      code += "\xcc".b * (stubs_at - code.bytesize) + stubs
      refuse.call(".text of #{code.bytesize} bytes") if code.bytesize > text_place[:size]
      patches << [text_place[:off], code]
      patches << [room[".rodata"][:off], contents[".rodata"]] if contents[".rodata"]
      patches << [room[".data"][:off], contents[".data"]] if contents[".data"]
      # what the crates call of the program's: a jump
      iface.each do |name, (addr, kind, _, off)|
        patches << [off, ["\xe9".b, own.call(defined[name]) - addr - 5].pack("al<")] if kind == :text
      end

      # The dynamic relocations: the hole's, and those that are over write a word that nothing reads.
      refuse.call("#{relative.size} addresses in data") if relative.size > index[:relative][:count]
      spare = index[:relative][:spare]
      all = relative.flat_map { |where, value| [where, R_RELATIVE, value] }
      all.concat([spare, R_RELATIVE, spare] * (index[:relative][:count] - relative.size))
      patches << [index[:relative][:off], all.pack("Q<Q<q<" * index[:relative][:count])]

      frames(index, contents[".eh_frame"] || "".b, patches, refuse)
      names(index, symbols, elf, base, patches)
      patches << [index[:build_id][0], Digest::SHA256.digest(elf.data).byteslice(0, index[:build_id][1])] if index[:build_id]
      patches
    end

    # The unwind records and their sorted table.
    def frames(index, bytes, patches, refuse)
      place = index[:room][".eh_frame"]
      table = index[:table]
      entries = []
      at = 0
      while at < bytes.bytesize
        length = bytes.unpack1("L<", offset: at)
        refuse.call("an unwind record of length #{length}") if length.zero? || length >= 0xffff_fff0 || at + 4 + length > bytes.bytesize
        cie = bytes.unpack1("L<", offset: at + 4)
        if cie != 0
          # (R: pcrel | sdata4, which is the encoding of QBE's and the assembler's records)
          from = at + 4 - cie
          refuse.call("an unwind record's encoding") unless from >= 0 && cie_encoding(bytes, from) == 0x1b
          pc = place[:addr] + at + 8 + bytes.unpack1("l<", offset: at + 8)
          entries << [pc, place[:addr] + at]
        end
        at += 4 + length
      end
      rest = place[:size] - bytes.bytesize
      refuse.call("#{entries.size} functions") if entries.size > table[:count] || rest.negative? || rest.between?(1, 19)
      # (what is over is one record that describes nothing: a CIE of padding)
      filler = rest.zero? ? "".b : [rest - 4, 0, 1, 0, 1, 0x78, 16].pack("L<L<CCCCC")
      filler += "\0".b * (rest - filler.bytesize) if rest.positive?
      patches << [place[:off], bytes + filler]
      entries.sort!
      words = entries.flat_map { |pc, fde| [pc - table[:addr], fde - table[:addr]] }.pack("l<*")
      patches << [table[:off], words + table[:after]]
      patches << [table[:count_off], [table[:total] - table[:count] + entries.size].pack("L<")]
    end

    def cie_encoding(bytes, at)
      aug = at + 9
      finish = bytes.index("\0", aug)
      text = bytes.byteslice(aug, finish - aug)
      return nil unless text.start_with?("z")

      pos = finish + 1
      3.times { pos += 1 while bytes.getbyte(pos) >= 0x80; pos += 1 }   # the two alignments and the return register
      pos += 1 while bytes.getbyte(pos) >= 0x80
      pos += 1
      text.each_char.drop(1).each do |c|
        return bytes.getbyte(pos) if c == "R"
        return nil   # (a personality or a language's data: no function of this route has one)
      end
      nil
    end

    # The program's symbols, for a debugger, a profiler and a backtrace: as many as there is room for.
    def names(index, symbols, elf, base, patches)
      place = index[:symbols]
      text = +"".b
      entries = []
      symbols.each do |s|
        next if s.name.empty? || !base[s.shndx] || entries.size == place[:count] || text.bytesize + s.name.bytesize + 1 > place[:strings]

        entries << [place[:string] + text.bytesize, s.type, 0, index[:room][elf.sections[s.shndx].name][:shndx], base[s.shndx] + s.value, s.size].pack("L<CCS<Q<Q<")
        text << s.name << "\0"
      end
      patches << [place[:off], entries.join + "\0".b * (24 * (place[:count] - entries.size))]
      patches << [place[:strings_off], text + "\0".b * (place[:strings] - text.bytesize)]
    end

    # ---- the base ----

    def power(n, least) = [least, 1 << (2 * n - 1).bit_length].max   # (at least twice what this program takes)

    # What a base is made for: two objects with one need get the same base.
    def need(elf)
      sizes = elf.sections.to_h { |s| [s.name, [s.size, 1].max.bit_length] }
      [sizes, elf.symbols.select { |s| s.shndx == UNDEF || s.bind != LOCAL }.map { |s| [s.name, s.shndx == UNDEF, s.bind] }.sort_by(&:inspect)].inspect.then { |t| Digest::SHA256.hexdigest(t) }
    end

    def make(dir, object, crates, cc)
      path = base_path(dir, crates, cc)
      known = read_index(path)
      elf = Elf.new(File.binread(object))
      return if check_object(elf)
      # (another program's base, or an earlier one, that has what this one needs)
      return if known.is_a?(Hash) && !catch(:refuse) { fill(known, elf) }.is_a?(String)

      FileUtils.mkdir_p(dir)
      work = "#{path}.#{Process.pid}"
      FileUtils.mkdir(work)
      File.open("#{path}.lock", "w") do |lock|
        return unless lock.flock(File::LOCK_EX | File::LOCK_NB)

        before = known.is_a?(Hash) ? known[:asked] : {}
        # (a name that nothing defines is the program's error: a base without what it asks for)
        index = build(elf, work, crates, cc, before)
        index = build(elf, work, crates, cc, before, false) if index[:refused]
        return if index[:refused] && known.is_a?(Hash)

        index[:made_for] = need(elf)
        image = index[:refused] ? "" : File.binread(File.join(work, "base"))
        body = Marshal.dump(index)
        File.binwrite(File.join(work, "file"), image + body + [body.bytesize, Zlib.crc32(body)].pack("Q<Q<"))
        File.rename(File.join(work, "file"), path)
      end
    ensure
      FileUtils.rm_rf(work) if work
    end

    def build(elf, work, crates, cc, before, with_needs = true)
      inputs = crates.map { |c| stamp(c) }
      refused = ->(why) { return {refused: "no base: #{why}", inputs: inputs} }
      symbols = elf.symbols
      crate_elfs = crates.map { |c| Elf.new(File.binread(c)) }
      crate_symbols = crate_elfs.flat_map { |e| e.symbols(globals: true) }
      have = {}
      crate_symbols.each { |s| have[s.name] = true if s.shndx != UNDEF }
      wanted = {"main" => true}
      crate_symbols.each { |s| wanted[s.name] = true if s.shndx == UNDEF && !have[s.name] }

      iface = {}
      symbols.each do |s|
        next if s.shndx == UNDEF || s.bind == LOCAL || !wanted[s.name]
        return refused.call("the name #{s.name}") unless s.name.match?(/\A[A-Za-z_][A-Za-z0-9_.]*\z/)

        kind = {".text" => :text, ".bss" => :bss, ".tbss" => :tls}[elf.sections[s.shndx].name]
        return refused.call("#{s.name} in #{elf.sections[s.shndx].name}") unless kind

        iface[s.name] = [kind, s.size]
      end
      sizes = ->(name) { (elf.section(name) || Elf::Section.new(0, name, 0, 0, 0, 0, 0)).size }
      count = [power(symbols.count { |s| s.type == FUNC || s.shndx != UNDEF }, 1024), power(sizes.call(".eh_frame") / 24, 1024)].max
      piece = [align(power(sizes.call(".text"), 65_536) / count, 16), 16].max
      room = {".rodata" => power(sizes.call(".rodata"), 16_384), ".data" => power(sizes.call(".data"), 32_768), ".bss" => power(sizes.call(".bss"), 32_768)}
      relative = power(sizes.call(".rela.data") / 24, 1024)
      # (the library functions that this program calls and the crates do not)
      needs = symbols.select { |s| s.shndx == UNDEF && !s.name.empty? && !have[s.name] && s.name.match?(/\A[A-Za-z_][A-Za-z0-9_.]*\z/) }.map(&:name)
      # (and the last base's program: two that take turns have one base)
      needs = (with_needs ? needs : []) | (before[:needs] || [])
      room.each_key { |k| room[k] = [room[k], before[k] || 0].max }
      relative = [relative, before[:relative] || 0].max
      count = [count, before[:count] || 0].max
      piece = [piece, before[:piece] || 0].max

      pad = "_" * 60
      asm = +".text\n.balign 64\n"
      iface.each { |n, (kind, _)| asm << ".globl #{n}\n.type #{n},@function\n#{n}: .fill #{THUNK},1,0xcc\n" if kind == :text }
      needs.each { |n| asm << "jmp *#{n}@GOTPCREL(%rip)\n" }
      asm << ".balign 64\n"
      count.times { |i| asm << format("nfcxx_hole.%06d%s: .cfi_startproc\n.fill %d,1,0xcc\n.cfi_endproc\n", i, pad, piece) }
      asm << "nfcxx_hole_end: .byte 0xcc\n"
      room.each do |name, size|
        asm << "#{name == ".rodata" ? ".section .rodata,\"a\",@progbits" : name}\n.balign 64\nnfcxx_hole#{name}: .skip #{size}\n"
      end
      asm << ".data\n.balign 8\nnfcxx_hole_spare: .rept #{relative}\n.quad nfcxx_hole.data\n.endr\n"
      iface.each do |n, (kind, size)|
        next if kind == :text

        asm << (kind == :bss ? ".bss\n" : ".section .tbss,\"awT\",@nobits\n") << ".balign 16\n.globl #{n}\n.type #{n},@#{kind == :tls ? "tls_object" : "object"}\n.size #{n},#{size}\n#{n}: .skip #{size}\n"
      end
      asm << ".section .note.GNU-stack,\"\",@progbits\n"
      File.write(File.join(work, "hole.s"), asm)
      hole = File.join(work, "hole.o")
      base = File.join(work, "base")
      log = File.join(work, "log")
      run = ->(*argv) { system(*argv, in: File::NULL, out: log, err: File::NULL) }
      return refused.call("the hole does not assemble") unless run.call("cc", "-c", File.join(work, "hole.s"), "-o", hole)

      libs = cc.drop_while { |a| !a.start_with?("-l") }
      return refused.call("the linker failed") unless run.call("cc", *(cc - libs), "-Wl,--trace", "-o", base, *crates, hole, *libs)

      # (--trace: the files that the linker read)
      inputs |= File.read(log).scan(%r{/[^\s():]+}).uniq.reject { |f| f.start_with?(work) || !File.file?(f) }.map { |f| stamp(File.realpath(f)) }
      describe(Elf.new(File.binread(base)), iface, count, piece, room, relative, crate_symbols, shared_names(inputs), refused)
        .merge(inputs: inputs, asked: room.merge(needs: needs, relative: relative, count: count, piece: piece))
    end

    # Every name in the shared libraries' symbol tables, and those that they take from others.
    def shared_names(inputs)
      inputs.flat_map do |path, *|
        next [] unless File.basename(path).match?(/\.so(\.|\z)/)

        data = File.binread(path)
        data.start_with?("\x7fELF".b) ? Elf.new(data).symbols(".dynsym").map(&:name) : []
      end.uniq
    end

    def describe(out, iface, count, piece, room, relative, crate_symbols, shared, refused)
      return refused.call("not a position independent program") unless out.type == 3

      all = out.symbols
      by_name = {}
      all.each { |s| (by_name[s.name] ||= []) << s if s.shndx != UNDEF && s.shndx < 0xff00 }
      one = ->(n) { (l = by_name[n]) && l.size == 1 ? l[0] : (return refused.call("no single #{n}")) }
      file_off = lambda do |addr|
        sec = out.sections.find { |s| s.flags & 2 != 0 && s.type != 8 && addr >= s.addr && addr < s.addr + s.size } or return refused.call("an address out of the file")
        addr - sec.addr + sec.off
      end
      result = {size: out.data.bytesize, room: {}, dynamic: {}}

      holes = all.each_with_index.select { |s, _| s.name.start_with?("nfcxx_hole.0") }
      first = holes.map { |s, _| s.value }.min
      return refused.call("the hole in pieces") unless holes.size == count && one.call("nfcxx_hole_end").value == first + count * piece
      result[:room][".text"] = {addr: first, off: file_off.call(first), size: count * piece, shndx: holes[0][0].shndx}
      room.each do |name, size|
        s = one.call("nfcxx_hole#{name}")
        result[:room][name] = {addr: s.value, off: name == ".bss" ? 0 : file_off.call(s.value), size: size, shndx: s.shndx}
      end
      result[:interface] = iface.to_h do |n, (kind, size)|
        s = one.call(n)
        [n, [s.value, kind, size, kind == :text ? file_off.call(s.value) : 0]]
      end

      # its symbols and their names
      numbers = holes.map { |_, i| i }.sort
      strings = holes.map { |s, _| s.name_off }.sort
      length = holes[0][0].name.bytesize + 1
      return refused.call("the symbols in pieces") unless numbers.last - numbers.first == count - 1 && strings.last - strings.first == (count - 1) * length
      symtab = out.section(".symtab")
      result[:symbols] = {off: symtab.off + 24 * numbers.first, count: count, string: strings.first, strings: count * length,
                          strings_off: out.sections[symtab.link].off + strings.first}

      # its dynamic relocations: those of its words, one after another
      spare = one.call("nfcxx_hole_spare").value
      dynsyms = out.symbols(".dynsym")
      mine = []
      out.sections.select { |s| s.type == 4 && s.flags & 2 != 0 }.each do |sec|
        out.relocations(sec).each_with_index do |(where, type, sym, _), i|
          if type == R_RELATIVE && where >= spare && where < spare + 8 * relative
            mine << sec.off + 24 * i
          elsif [R_GLOB_DAT, R_JUMP_SLOT].include?(type)
            s = dynsyms[sym]
            (result[:dynamic][s.name] ||= [where, s.type == FUNC]) if s.shndx == UNDEF
          end
        end
      end
      mine.sort!
      return refused.call("the relocations in pieces") unless mine.size == relative && mine.last - mine.first == 24 * (relative - 1)
      result[:relative] = {off: mine.first, count: relative, spare: spare}

      # its unwind records, and their places in the table
      hdr = out.section(".eh_frame_hdr")
      return refused.call("no table of the unwind records") unless hdr && out.data.byteslice(hdr.off, 4) == "\x01\x1b\x03\x3b".b
      total = out.data.unpack1("L<", offset: hdr.off + 8)
      entries = out.data.unpack("l<l<" * total, offset: hdr.off + 12).each_slice(2).map { |pc, fde| [pc + hdr.addr, fde + hdr.addr] }
      from = entries.index { |pc, _| pc >= first }
      ours = from ? entries[from, count] : []
      return refused.call("the unwind records in pieces") unless ours.size == count && ours.last[0] == first + (count - 1) * piece
      fdes = ours.map(&:last).sort
      long = out.data.unpack1("L<", offset: file_off.call(fdes[0])) + 4
      return refused.call("the unwind records apart") unless fdes.last - fdes.first == long * (count - 1)
      result[:room][".eh_frame"] = {addr: fdes.first, off: file_off.call(fdes.first), size: long * count, shndx: 0}
      # (the entries after the hole's move up when a program has fewer functions)
      result[:table] = {addr: hdr.addr, off: hdr.off + 12 + 8 * from, count: count, total: total, count_off: hdr.off + 8,
                        after: out.data.byteslice(hdr.off + 12 + 8 * (from + count), 8 * (total - from - count))}

      note = out.section(".note.gnu.build-id")
      result[:build_id] = [note.off + 16, note.size - 16] if note

      # the names that a program's object may refer to: global ones, or hidden ones of the crates, that are one symbol
      hidden = {}
      crate_symbols.each { |s| hidden[s.name] = true if s.shndx != UNDEF }
      usable = []
      by_name.each do |n, l|
        next if n.empty? || iface.key?(n) || n.start_with?("nfcxx_hole")

        open = l.select { |s| s.bind != LOCAL }
        open = l if open.empty? && hidden[n]
        next if open.empty?

        kind = open.size > 1 || open[0].type == TLS ? SEVERAL : open[0].type == FUNC ? FUNCTION : OBJECT
        usable << [n, kind == SEVERAL ? 0 : open[0].value, kind]
      end
      taken = usable.to_h { |n, *| [n, true] }
      (shared | dynsyms.map(&:name)).each { |n| usable << [n, 0, SHARED] unless n.empty? || taken[n] || iface.key?(n) }
      usable.sort_by!(&:first)
      result[:count] = usable.size
      at = 0
      offsets = usable.map { |n, _| (at += n.bytesize) - n.bytesize } << at
      result[:names] = usable.map(&:first).join.b
      result[:name_at] = offsets.pack("L<*")
      result[:name_values] = usable.flat_map { |_, value, kind| [value, kind] }.pack("Q<C" * usable.size)
      result
    end
  end

  # ---- one build's link ----

  attr_reader :path

  # The object is not there yet; CRATES names a file with the crates' objects.
  def initialize(dir, object, out, crates, cc)
    @dir, @object, @out, @cc = dir, object, out, cc
    @crates = File.readlines(crates, chomp: true)
    @path = MrustcRelink.base_path(dir, @crates, cc)
  rescue SystemCallError => e
    @index = "#{e.class}: #{e.message}"
  end

  # What does not depend on the object: the base's index, and a copy of it beside the output.
  def prepare
    @index ||= File.symlink?(@out) || (File.exist?(@out) && !File.file?(@out)) ? "an output that is not a file" : MrustcRelink.read_index(@path)
    return if @index.is_a?(String)

    @staged = "#{@out}.nfcxx-#{Process.pid}"
    File.open(@path, "rb") do |from|
      @file = File.open(@staged, File::WRONLY | File::CREAT | File::EXCL | File::BINARY, 0o777)
      @index = "a short copy" unless IO.copy_stream(from, @file, @index[:size]) == @index[:size]
    end
    @file.flush
  rescue SystemCallError => e
    @index = "#{e.class}: #{e.message}"
  end

  def link
    prepare unless @index
    return @index if @index.is_a?(String)

    elf = Elf.new(File.binread(@object))
    why = MrustcRelink.check_object(elf)
    return why if why

    patches = catch(:refuse) { MrustcRelink.fill(@index, elf) }
    return patches if patches.is_a?(String)

    patches.each { |off, bytes| raise IOError, "a short write" unless @file.pwrite(bytes, off) == bytes.bytesize }
    @file.close
    # (as a linker does; also, ext4 writes a file out to the disk at once when a rename puts it in another's place)
    FileUtils.rm_f(@out)
    File.rename(@staged, @out)
    @staged = nil
    true
  rescue SystemCallError, IOError, ArgumentError, TypeError, NoMethodError => e
    "#{e.class}: #{e.message}"
  ensure
    drop
  end

  def drop
    @file&.close
    FileUtils.rm_f(@staged) if @staged
    @file = @staged = nil
  end

  # After a refusal: the object and the list are kept for `start`, which makes a base with room for them in a process of
  # its own. This is before the driver has its answer: it links then, and removes the object when that is done.
  def keep
    return unless @path && @crates.all? { |c| c.start_with?("/") }

    FileUtils.mkdir_p(@dir)
    @kept = File.join(@dir, "for-#{Process.pid}")
    FileUtils.mkdir(@kept)
    FileUtils.cp(@object, File.join(@kept, "prog.o"))
    File.write(File.join(@kept, "crates"), @crates.map { |c| "#{c}\n" }.join)
    true
  rescue SystemCallError
    unkeep
  end

  def unkeep
    FileUtils.rm_rf(@kept) if @kept
    @kept = nil
  end

  # Whether to make a base of what was kept: not when a base made for this very need refused it too, or none can be made.
  def make_later
    return unless @kept

    made = @index.is_a?(Hash) && @index[:made_for] == MrustcRelink.need(Elf.new(File.binread(File.join(@kept, "prog.o"))))
    return true unless made || MrustcRelink.read_index(@path).to_s.start_with?("no base: ")

    unkeep
  rescue SystemCallError, ArgumentError
    unkeep
  end

  def start
    iseq = File.join(__dir__, "nfcxx-iseq-cache.rb")
    require "rbconfig"
    pid = spawn("nice", RbConfig.ruby, "--disable-gems", "-r#{iseq}", __FILE__, "--remove", @dir, File.join(@kept, "prog.o"), File.join(@kept, "crates"), *@cc,
                in: File::NULL, out: File::NULL, err: File::NULL, pgroup: true)
    Process.detach(pid)
  rescue SystemCallError
    unkeep
  end
end

if $PROGRAM_NAME == __FILE__
  remove = ARGV.delete("--remove")   # (the object's directory, which was made for this)
  dir, object, crates, *cc = ARGV
  GC.disable   # (one short run)
  begin
    MrustcRelink.make(dir, object, File.readlines(crates, chomp: true), cc)
  ensure
    FileUtils.rm_rf(File.dirname(object)) if remove
  end
end
