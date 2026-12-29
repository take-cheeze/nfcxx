# frozen_string_literal: true

# Compares two x86-64 ELF relocatable objects function by function and object by object, to check that a cached or
# incremental build is the clean build (docs/notes/cxx-driver.md). The idea is Clangwerk's bench/objcheck.cpp and objsame.py
# (https://github.com/bonninr/clangwerk).
#
#   ruby scripts/objcheck.rb [--padding] A.o B.o     exit 0: the same; 1: differences, listed on stdout
#
# Tolerated: where a definition is placed, the names of assembler labels, and whether a reference is a relocation against
# a symbol, against a section symbol plus an offset, or already resolved by the assembler. Compared: the set of defined and
# undefined symbols, binding, visibility, type and size, every instruction, every reference by what it refers to (anonymous
# constants by their bytes), data bytes, the .init_array order, and the unwind records (.eh_frame and exception tables).
#
# --padding (not the default) also tolerates the alignment NOPs inside a function: a loop aligned to 64 bytes in a function
# aligned to 16 gets padding that depends on where the function lands. NOPs are then left out, sizes are not compared, and
# a place in code (a jump target, a jump table entry, a CFI advance, an exception table's call site) is the number of the
# instruction.
require "open3"

module ObjCheck
  Section = Struct.new(:index, :name, :type, :flags, :offset, :size, :link, :info, :entsize, :data)
  Symbol_ = Struct.new(:name, :value, :size, :bind, :type, :vis, :shndx)
  Reloc = Struct.new(:offset, :type, :sym, :addend)

  EXEC = 0x4
  MERGE_STRINGS = 0x30
  NOBITS = 8
  OBJECT = 1
  FUNC = 2
  SECTION = 3
  FILE_SYM = 4
  # relocation type => [bytes patched, PC-relative]
  RELOCS = { 1 => [8, false], 2 => [4, true], 4 => [4, true], 9 => [4, true], 10 => [4, false], 11 => [4, false],
             19 => [4, true], 20 => [4, true], 21 => [4, false], 22 => [4, true], 23 => [4, false], 24 => [8, true],
             41 => [4, true], 42 => [4, true] }.freeze

  PADDING = /\A(?:data16 |cs )*(?:nop|int3|xchg\s+%ax,%ax)/

  class Obj
    attr_reader :sections, :symbols, :relocs, :path

    def initialize(path, padding: false)
      @path = path
      @padding = padding
      bytes = File.binread(path)
      raise "#{path}: not an x86-64 ELF relocatable" unless bytes.start_with?("\x7FELF\x02\x01".b) && bytes[16, 4].unpack("vv") == [1, 62]

      shoff = bytes[0x28, 8].unpack1("Q<")
      shentsize, shnum, shstrndx = bytes[0x3a, 6].unpack("vvv")
      headers = Array.new(shnum) { |i| bytes[shoff + i * shentsize, 64].unpack("L<L<Q<Q<Q<Q<L<L<Q<Q<") }
      names = bytes[headers[shstrndx][4], headers[shstrndx][5]]
      @sections = headers.each_with_index.map do |h, i|
        data = h[1] == NOBITS ? "".b : bytes[h[4], h[5]]
        Section.new(i, names[h[0]..].unpack1("Z*"), h[1], h[2], h[4], h[5], h[6], h[7], h[9], data)
      end
      table = @sections.find { |s| s.type == 2 }
      strings = @sections[table.link].data
      @symbols = (0...table.size / 24).map do |i|
        name, info, other, shndx, value, size = table.data[i * 24, 24].unpack("L<CCS<Q<Q<")
        Symbol_.new(strings[name..].unpack1("Z*"), value, size, info >> 4, info & 15, other & 3, shndx)
      end
      @relocs = Hash.new { |h, k| h[k] = [] }
      @sections.each do |s|
        next unless s.type == 4

        (s.size / 24).times do |i|
          off, info, addend = s.data[i * 24, 24].unpack("Q<Q<q<")
          @relocs[s.info] << Reloc.new(off, info & 0xffffffff, @symbols[info >> 32], addend)
        end
      end
      @relocs.each_value { |list| list.sort_by!(&:offset) }
    end

    def reloc_list(index) = @relocs.fetch(index, [])

    def defined?(sym) = sym.shndx.positive? && sym.shndx < 0xff00

    # the symbols that name a definition: no section and file symbols, no assembler labels
    def named
      @named ||= @symbols.drop(1).reject { |s| s.type == SECTION || s.type == FILE_SYM || s.name.empty? || s.name.start_with?(".L") }
    end

    def in_section(index)
      @by_section ||= named.select { |s| defined?(s) }.group_by(&:shndx).transform_values { |l| l.sort_by(&:value) }
      @by_section.fetch(index, [])
    end

    # offsets of a section where something begins: a symbol, or the target of a reference
    def boundaries(index)
      @boundaries ||= begin
        marks = Hash.new { |h, k| h[k] = [] }
        @symbols.each { |s| marks[s.shndx] << s.value if defined?(s) && s.type != SECTION }
        @relocs.each do |from, list|
          code = @sections[from].flags.anybits?(EXEC)
          list.each do |r|
            next unless defined?(r.sym) && r.sym.type == SECTION

            pc = RELOCS.dig(r.type, 1)
            # (from code the addend is short of the target by the bytes between the field and the instruction's end)
            marks[r.sym.shndx] << r.sym.value + r.addend + (code && pc ? 4 : 0)
          end
        end
        marks.transform_values { |l| l.uniq.sort }
      end
      @boundaries.fetch(index, [])
    end

    # what the address OFFSET of section INDEX is, without saying where in the object it is
    def describe(index, offset, seen = {})
      sec = @sections[index]
      sym = in_section(index).reverse_each.find { |s| s.value <= offset && offset < s.value + [s.size, 1].max }
      if sym
        return "#{sym.name}:i#{number(index, offset) - number(index, sym.value)}" if @padding && sec.flags.anybits?(EXEC)

        return plus(sym.name, offset - sym.value)
      end

      if sec.flags.allbits?(MERGE_STRINGS)
        return "str:#{sec.data[offset..].to_s.unpack1('Z*').inspect}"
      end
      return "#{sec.name}[#{offset}]" if sec.type == NOBITS || offset >= sec.size
      return "cycle" if seen[[index, offset]]

      seen = seen.merge([index, offset] => true)
      stop = boundaries(index).find { |b| b > offset } || sec.size
      "#{sec.name}{#{contents(index, offset, stop, seen).join(' ')}}"
    end

    def plus(name, off) = off.zero? ? name : "#{name}#{off.positive? ? '+' : ''}#{off}"

    # the bytes of [start, stop) with the relocated fields zeroed, then each relocation; trailing zeros left out
    def contents(index, start, stop, seen = {}, strip: true)
      sec = @sections[index]
      bytes = sec.type == NOBITS ? "".b : sec.data[start...stop].to_s.dup
      refs = reloc_list(index).select { |r| r.offset >= start && r.offset < stop }.map do |r|
        width, = RELOCS.fetch(r.type) { raise "#{@path}: relocation type #{r.type}" }
        bytes[r.offset - start, width] = "\0".b * width
        "@#{r.offset - start}:#{r.type}:#{target(r, r.offset - start, seen)}"
      end
      bytes = bytes.sub(/\0+\z/n, "") if strip && refs.empty?
      [bytes.unpack1("H*"), *refs]
    end

    # a relocation in data. A PC-relative one into code from a table is a jump table entry: its addend includes the
    # entry's place in the table.
    def target(rel, place, seen = {})
      sym = rel.sym
      return plus(sym.name, rel.addend) unless defined?(sym) && (sym.type == SECTION || sym.name.start_with?(".L"))

      off = sym.value + rel.addend
      off -= place if RELOCS.fetch(rel.type)[1] && @sections[sym.shndx].flags.anybits?(EXEC)
      describe(sym.shndx, off, seen)
    end

    # what a relocation in code refers to; AFTER is the distance from the field to the instruction's end
    def code_target(rel, after)
      sym = rel.sym
      pc = RELOCS.fetch(rel.type) { raise "#{@path}: relocation type #{rel.type}" }[1]
      add = rel.addend + (pc ? after : 0)
      return plus(sym.name, add) unless defined?(sym) && (sym.type == SECTION || sym.name.start_with?(".L"))

      describe(sym.shndx, sym.value + add)
    end

    # {section index => [[address, text, next address]]}
    def disassembly
      @disassembly ||= begin
        out, err, status = Open3.capture3("objdump", "-d", "-z", "--no-show-raw-insn", "-w", @path)
        raise "objdump #{@path}: #{err}" unless status.success?

        order = @sections.select { |s| s.flags.anybits?(EXEC) && s.size.positive? }
        result = {}
        current = nil
        out.each_line do |line|
          if (m = line.match(/\ADisassembly of section (.*):$/))
            current = order.shift
            raise "#{@path}: objdump's sections are not the headers' (#{m[1]})" unless current && current.name == m[1]

            result[current.index] = []
          elsif current && (m = line.match(/\A\s*([0-9a-f]+):\t(.*)$/))
            result[current.index] << [m[1].to_i(16), m[2].rstrip]
          end
        end
        result.each do |index, list|
          list.each_with_index { |row, i| row << (i + 1 < list.size ? list[i + 1][0] : @sections[index].size) }
        end
        result
      end
    end

    # how many instructions of the section, padding left out, are before ADDRESS
    def number(index, address)
      @numbered ||= {}
      list = (@numbered[index] ||= disassembly.fetch(index, []).reject { |_, t, _| t.match?(PADDING) }.map(&:first))
      list.bsearch_index { |a| a >= address } || list.size
    end

    # the instructions of [start, stop), normalized
    def code(index, start, stop, name)
      rows = disassembly.fetch(index, []).select { |a, _, _| a >= start && a < stop }
      rows = rows.reject { |_, t, _| t.match?(PADDING) } if @padding
      rels = reloc_list(index)
      text = rows.map do |addr, insn, nxt|
        insn = insn.sub(/\s*#.*\z/, "").gsub(/\s+/, " ")
        here = rels.bsearch_index { |r| r.offset >= addr }
        mine = []
        while here && here < rels.size && rels[here].offset < nxt
          mine << rels[here]
          here += 1
        end
        if mine.empty?
          if (m = insn.match(/\A((?:\S+ )?(?:j\w+|call\w*|loop\w*|xbegin)) ([0-9a-f]+)( <.*>)?\z/))
            to = m[2].to_i(16)
            inside = to >= start && to < stop
            "#{m[1]} #{inside ? "->#{@padding ? number(index, to) - number(index, start) : to - start}" : describe(index, to)}"
          elsif (m = insn.match(/(-?0x[0-9a-f]+)\(%rip\)/))
            disp = Integer(m[1])
            "#{m.pre_match}[#{describe(index, nxt + disp)}](%rip)#{m.post_match}"
          else
            insn
          end
        else
          insn = insn.sub(/<[^>]*>/, "").sub(/\b[0-9a-f]+ \z/, "T").sub(/0x0\(%rip\)/, "(%rip)").rstrip
          insn = insn.sub(/\A((?:\S+ )?(?:j\w+|call\w*)) [0-9a-f]+\z/, '\1 T')
          "#{insn} {#{mine.map { |r| "#{r.type}:#{code_target(r, nxt - r.offset)}" }.join(',')}}"
        end
      end
      # padding up to the next function
      text.pop while text.last&.match?(PADDING)
      raise "#{@path}: no instructions for #{name}" if text.empty? && stop > start

      text
    end

    # [name, record] of every definition
    def definitions
      named.select { |s| defined?(s) || s.shndx == 0xfff1 || s.shndx == 0xfff2 }.map do |s|
        code_symbol = s.shndx < 0xff00 && @sections[s.shndx].flags.anybits?(EXEC)
        rec = { bind: s.bind, vis: s.vis, type: s.type, size: @padding && code_symbol ? nil : s.size }
        if s.shndx >= 0xff00 # SHN_ABS, SHN_COMMON
          rec[:body] = [s.shndx == 0xfff2 ? "common align #{s.value}" : "abs #{s.value}"]
        else
          sec = @sections[s.shndx]
          stop = s.size.positive? ? s.value + s.size : (in_section(s.shndx).map(&:value).find { |v| v > s.value } || sec.size)
          rec[:section] = sec.name
          rec[:flags] = sec.flags & ~0x200 # SHF_GROUP
          rec[:body] = if sec.flags.anybits?(EXEC)
                         code(s.shndx, s.value, stop, s.name)
                       else
                         contents(s.shndx, s.value, stop, strip: false)
                       end
        end
        [s.name, rec]
      end
    end

    def undefined = named.select { |s| s.shndx.zero? }.map { |s| "#{s.name} bind=#{s.bind} type=#{s.type}" }.sort

    # .init_array and the like run in order
    def arrays
      @sections.select { |s| s.name.match?(/\A\.(init_array|fini_array|preinit_array|ctors|dtors)/) }
               .map { |s| [s.name, contents(s.index, 0, s.size, strip: false)] }
               .sort_by(&:first)
    end

    # {function => the unwind records that cover it}: each CIE and FDE without their addresses, and the exception table
    def unwind
      result = Hash.new { |h, k| h[k] = [] }
      @sections.select { |s| s.name == ".eh_frame" }.each do |sec|
        cies = {}
        rels = reloc_list(sec.index).to_h { |r| [r.offset, r] }
        pos = 0
        while pos + 4 <= sec.size
          len = sec.data[pos, 4].unpack1("L<")
          break if len.zero?

          id = sec.data[pos + 4, 4].unpack1("L<")
          if id.zero?
            personality = rels.values.select { |r| r.offset > pos && r.offset < pos + 4 + len }.map { |r| code_target(r, 0) }
            cies[pos] = "#{sec.data[pos + 8, len - 4].sub(/\0+\z/n, '').unpack1('H*')} #{personality.join(',')}"
          else
            begins = rels.fetch(pos + 8) { raise "#{@path}: an FDE without a relocation" }
            off = begins.sym.value + begins.addend
            fn = describe(begins.sym.shndx, off)
            range = sec.data[pos + 12, 4].unpack1("L<")
            lsda = rels.values.select { |r| r.offset > pos + 8 && r.offset < pos + 4 + len }.map do |r|
              target(r, 0)
            end
            body = sec.data[pos + 16, len - 12].dup
            rels.each_value do |r|
              body[r.offset - pos - 16, RELOCS.fetch(r.type)[0]] = "\0" * RELOCS.fetch(r.type)[0] if r.offset >= pos + 16 && r.offset < pos + 4 + len
            end
            fde = body.sub(/\0+\z/n, "").unpack1("H*")
            if @padding
              # (the augmentation data's length, then the instructions)
              fde = cfi(body.bytes, 1 + body.getbyte(0), begins.sym.shndx, off).join(" ")
              range = nil
              lsda = rels.values.select { |r| r.offset > pos + 8 && r.offset < pos + 4 + len }
                         .map { |r| call_sites(r, begins.sym.shndx, off) }
            end
            result[fn] << "cie=#{cies[pos + 4 - id]} range=#{range} fde=#{fde} lsda=#{lsda.join(',')}"
          end
          pos += 4 + len
        end
      end
      result
    end

    # the call frame instructions, each place as an instruction's number in the function (code_alignment_factor 1)
    def cfi(bytes, pos, index, start)
      out = []
      pc = start
      uleb = lambda do
        value = shift = 0
        loop do
          byte = bytes.fetch(pos)
          pos += 1
          value |= (byte & 0x7f) << shift
          shift += 7
          return value if byte < 0x80
        end
      end
      advance = lambda do |width|
        pc += bytes[pos, width].reverse.reduce(0) { |v, b| (v << 8) | b }
        pos += width
      end
      while pos < bytes.size
        op = bytes[pos]
        pos += 1
        row = case op
              when 0 then next
              when 0x40..0x7f then pc += op & 0x3f
                                   next
              when 2 then advance.call(1)
                          next
              when 3 then advance.call(2)
                          next
              when 4 then advance.call(4)
                          next
              when 0x80..0xbf then [op, uleb.call]
              when 0xc0..0xff, 0x0a, 0x0b then [op]
              when 0x06, 0x07, 0x08, 0x0d, 0x0e, 0x2e then [op, uleb.call]
              when 0x05, 0x09, 0x0c then [op, uleb.call, uleb.call]
              else raise "#{@path}: call frame instruction #{op}"
              end
        out << "i#{number(index, pc) - number(index, start)}:#{row.join(',')}"
      end
      out
    end

    # the exception table at REL: its call sites as instruction numbers of the function at START, the rest as it is
    def call_sites(rel, index, start)
      table = rel.sym.shndx
      sec = @sections[table]
      base = rel.sym.value + rel.addend
      bytes = sec.data.bytes
      pos = base
      uleb = lambda do
        value = shift = 0
        loop do
          byte = bytes.fetch(pos)
          pos += 1
          value |= (byte & 0x7f) << shift
          shift += 7
          return value if byte < 0x80
        end
      end
      raise "#{@path}: exception table with a landing pad base" unless bytes[pos] == 0xff

      pos += 1
      types = bytes[pos]
      pos += 1
      types_at = types == 0xff ? nil : uleb.call
      raise "#{@path}: call site encoding #{bytes[pos]}" unless bytes[pos] == 1

      pos += 1
      stop = uleb.call + pos
      at = ->(off) { number(index, start + off) - number(index, start) }
      sites = []
      while pos < stop
        from = uleb.call
        length = uleb.call
        pad = uleb.call
        sites << "i#{at.call(from)}-i#{at.call(from + length)}->#{pad.zero? ? 0 : "i#{at.call(pad)}"}:#{uleb.call}"
      end
      finish = boundaries(table).find { |b| b > base } || sec.size
      "types=#{types},#{types_at.nil?} sites=#{sites.join(' ')} rest=#{contents(table, stop, finish).join(' ')}"
    end

    def summary
      defs = Hash.new { |h, k| h[k] = [] }
      definitions.each { |name, rec| defs[name] << rec }
      defs.each_value { |l| l.sort_by!(&:to_s) }
      { defs: defs, undefined: undefined, arrays: arrays, unwind: unwind }
    end
  end

  module_function

  def first_difference(a, b)
    n = [a.size, b.size].max
    i = (0...n).find { |k| a[k] != b[k] }
    i && "at #{i}: #{a[i].inspect} | #{b[i].inspect}"
  end

  # the differences of two objects, as lines of text; empty when they are the same
  def compare(path_a, path_b, padding: false)
    a = Obj.new(path_a, padding: padding).summary
    b = Obj.new(path_b, padding: padding).summary
    out = []
    (a[:defs].keys | b[:defs].keys).sort.each do |name|
      x = a[:defs].fetch(name, [])
      y = b[:defs].fetch(name, [])
      next if x == y

      if x.size != y.size
        out << "#{name}: #{x.size} definition(s) | #{y.size}"
        next
      end
      x.zip(y).each do |p, q|
        next if p == q

        (p.keys | q.keys).each do |k|
          next if p[k] == q[k]

          out << "#{name}: #{k} #{k == :body ? first_difference(p[k], q[k]) : "#{p[k].inspect} | #{q[k].inspect}"}"
        end
      end
    end
    %i[undefined arrays].each do |k|
      out << "#{k}: only first #{(a[k] - b[k]).inspect}, only second #{(b[k] - a[k]).inspect}" if a[k] != b[k]
    end
    (a[:unwind].keys | b[:unwind].keys).sort.each do |fn|
      x = a[:unwind].fetch(fn, []).sort
      y = b[:unwind].fetch(fn, []).sort
      out << "unwind #{fn}: #{first_difference(x, y)}" if x != y
    end
    out
  end
end

if $PROGRAM_NAME == __FILE__
  padding = !ARGV.delete("--padding").nil?
  abort "usage: objcheck.rb [--padding] A.o B.o" unless ARGV.size == 2
  diffs = ObjCheck.compare(*ARGV, padding: padding)
  puts diffs
  exit diffs.empty? ? 0 : 1
end
