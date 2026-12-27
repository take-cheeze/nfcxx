# ld -r for macOS: one object file of several (scripts/nfld-macho-link.rb has the programs' and libraries' linker; docs/notes/nfld.md).

module Nfld
  # The inputs are read, cut and matched as a program's, so one of several equal inline functions stays; then the pieces keep their
  # relocations, with the symbols' new numbers. Names that are private to the output become the file's own.
  class MachPartial < MachLinker
    PC_RELATIVE = [2, 3, 5, 8].freeze

    def initialize(options)
      super
      raise Unsupported, "-r with -dead_strip" if options.dead_strip # (Apple's ld does not take it either)
      @program = false
      @auto = {}     # the weak definitions that a later link may make private (their address is not used)
      @numbers = {}  # a symbol -> its number
      @starts = {}   # a piece -> the symbol at its start that is made here
      @base = 0
    end

    def link
      read_inputs
      resolve
      name_aliases
      settle
      coalesce
      merge_literals
      check
      assign
      scan_unwind
      tables = add_tables
      order unless @o.order_file.nil?
      place_all
      number_symbols
      write_object(tables)
      write_dependencies unless @o.dependencies.nil?
    end

    # (what an object asks to be linked with, a later link reads)
    def linked_with(words) = nil

    def define(s, obj, type, number, desc, value, hidden)
      @auto[s] = true if desc & 0xc0 == 0xc0 && type & 0x10 == 0
      super
    end

    def need_got(s) = nil

    # The sections keep their names.
    def output(segment, name, flags)
      key = "#{segment},#{name}"
      out = @by_name[key]
      if out.nil?
        out = MachSection.new(segment, name, flags, 0)
        @by_name[key] = out
        @sections << out
      elsif out.flags & 255 != flags & 255 then raise Unsupported, "section #{key} has another type in another file"
      else out.flags |= flags
      end
      out
    end

    def assign
      commons = @globals.each_value.select { |s| s.kind == 2 } # (these stay commons)
      commons.each { |s| s.kind = -1 }
      super
      commons.each { |s| s.kind = 2 }
    end

    # The unwind information, which the inputs' pieces have by function: __LD,__compact_unwind, and __eh_frame for what that has not.
    def add_tables
      rows = @sections.flat_map { |out| out.pieces.flat_map { |piece| (piece.unwind || []).map { |u| [piece, u] } } }
      @compact = own("__LD", "__compact_unwind", 0x02000000, 32 * rows.size, 8, "\0".b * (32 * rows.size)) unless rows.empty?
      unless @fdes.empty?
        at = 0
        (@cies + @fdes).each do |r|
          r.addr = at
          at += r.size
        end
        @eh_piece = own("__TEXT", "__eh_frame", 0x6800000b, at, 8, "\0".b * at)
      end
      rows
    end

    def place_all
      zero, full = @sections.partition(&:zero?)
      @sections = full + zero
      raise Unsupported, "more than 255 sections" if @sections.size > 255
      at = 0
      @sections.each_with_index do |out, i|
        out.index = i + 1
        at = Nfld.align(at, out.align)
        out.addr = at
        at = place_pieces(out)
      end
    end

    # ---- the symbols: debugging entries, the file's own, those that others see, the undefined

    def number_symbols
      @strtab = " \0".b
      @string_at = {}
      @rows = "".b
      @count = 0
      @objects.each { |obj| obj.debug["__debug_info"].nil? ? old_debug_map(obj) : debug_map(obj) } if @o.strip == 0
      used = {}
      @sections.each do |out|
        out.pieces.each do |piece|
          rels = piece.rels || []
          2.step(rels.size - 1, 5) do |i|
            used[rels[i]] = true
            used[rels[i + 2]] = true unless rels[i + 2].nil?
          end
        end
      end
      named = {} # the pieces that a name starts
      @objects.each do |obj|
        obj.symbols.each do |s|
          next if s.nil? || s.name.nil? || !s.obj.equal?(obj) || !placed?(s) || external?(s) || s.kind < 3
          own_piece = s.piece.nil? || s.piece.obj.equal?(obj) && s.piece.section.type != 2
          next if !used.key?(s) && (s.name.start_with?("l", "L") || !own_piece || @numbers.key?(s))
          number(s, type_of(s), s.name)
          named[s.piece] = true if s.value == 0 && !s.piece.nil?
        end
      end
      seen = @globals.values.select { |s| external?(s) }.sort_by(&:name)
      seen.each { |s| named[s.piece] = true if s.value == 0 && !s.piece.nil? }
      @sections.each do |out|
        next if out.segment == "__LD" # (which is not cut at symbols)
        whole = [2, 3, 4, 5, 14].include?(out.flags & 255) # (cut by their contents)
        out.pieces.each { |piece| start_symbol(piece) if !named.key?(piece) && !whole && piece.size > 0 }
      end
      @fdes.each { |fde| [fde.function, fde.lsda].each { |s| used[s] = true if !s.nil? && s.name.nil? } }
      used.each_key { |s| start_symbol(home(s)) if s.name.nil? && !s.piece.nil? }
      seen.each { |s| number(s, type_of(s) | 1, s.name) }
      @globals.values.select { |s| s.kind.between?(0, 2) && (used.key?(s) || s.user || s.kind == 2 || @personalities.include?(s)) }.sort_by(&:name).each do |s|
        s.weak_ref = false if s.kind == 2
        @numbers[s] = @count
        s.kind == 2 ? row(add_string(s.name), 1, 0, exponent(s.align) << 8, s.size) : row(add_string(s.name), 1, 0, s.weak_ref ? 0x40 : 0, 0)
      end
    end

    def exponent(size)
      n = 0
      n += 1 while 1 << n < size
      n
    end

    # Whether a definition stays one that other files can use
    def external?(s)
      return false if s.kind < 3 || s.name.nil? || !@globals[s.name].equal?(s) || !placed?(s)
      !s.hidden || @o.keep_private || (s.kind == 3 && @auto.key?(s) && @o.exported.nil? && @o.unexported.nil?)
    end

    def type_of(s) = (s.piece.nil? ? 2 : 0x0e) | (s.hidden && external?(s) && !@auto.key?(s) ? 0x10 : 0)

    def number(s, type, name)
      desc = (s.kept ? 0x20 : 0) | (s.alt ? 0x200 : 0)
      desc |= 0x80 | (s.hidden && @auto.key?(s) ? 0x40 : 0) if s.kind == 3 && type & 1 == 1
      @numbers[s] = @count
      row(add_string(name), type, s.piece.nil? ? 0 : home(s).out.index, desc, address(s))
    end

    def start_symbol(piece)
      return @starts[piece] if @starts.key?(piece)
      s = MachSymbol.new("ltmp#{@starts.size}")
      s.kind = 4
      s.piece = piece
      @starts[piece] = s
      number(s, 0x0e, s.name)
      s
    end

    # ---- the output

    def write_object(rows)
      texts = @sections.map { |out| out.zero? ? "".b : contents(out) }
      tables = @sections.map { |out| out.zero? ? "".b : relocations(out, texts[out.index - 1]) }
      fill_unwind(rows, texts, tables) unless @compact.nil?
      fill_eh_frame(texts[@eh_piece.out.index - 1], tables[@eh_piece.out.index - 1]) unless @eh_piece.nil?
      @strtab << "\0" * (Nfld.align(@strtab.bytesize, 8) - @strtab.bytesize)
      extra = "".b
      count = 2
      if @o.min_os > 0
        extra << [0x32, 24, @o.platform, @o.min_os, @o.sdk, 0].pack("V6")
        count += 1
      end
      @objects.flat_map(&:options).uniq.each do |words|
        body = padded([words.size].pack("V") + words.map { |w| w.b + "\0" }.join + "\0" * 4)
        extra << [0x2d, 8 + body.bytesize].pack("VV") << body
        count += 1
      end
      head = 32 + 72 + 80 * @sections.size + 24 + extra.bytesize
      start = Nfld.align(head, 16)
      last = @sections.reject(&:zero?).last
      size = last.nil? ? 0 : last.addr + last.size
      at = Nfld.align(start + size, 8)
      places = tables.map do |table|
        place = table.empty? ? 0 : at
        at += table.bytesize
        place
      end
      whole = @sections.empty? ? 0 : @sections.last.addr + @sections.last.size
      out = [0xfeedfacf, MachObject::MACHINE, 0, 1, count, head - 32, @objects.all?(&:subsections) ? 0x2000 : 0, 0].pack("V*")
      out << [0x19, 72 + 80 * @sections.size, "", 0, whole, start, size, 7, 7, @sections.size, 0].pack("VVa16Q<Q<Q<Q<VVVV")
      @sections.each_with_index do |s, i|
        out << [s.name, s.segment, s.addr, s.size, s.zero? ? 0 : start + s.addr, exponent(s.align), places[i], tables[i].bytesize / 8, s.flags, 0, 0, 0]
               .pack("a16a16Q<Q<V8")
      end
      out << [2, 24, at, @count, at + @rows.bytesize, @strtab.bytesize].pack("V6") << extra
      @sections.each_with_index do |s, i|
        next if s.zero?
        out << "\0".b * (start + s.addr - out.bytesize) << texts[i]
      end
      out << "\0".b * (Nfld.align(start + size, 8) - out.bytesize)
      tables.each { |table| out << table }
      out << @rows << @strtab
      File.delete(@o.out) if File.file?(@o.out)
      File.binwrite(@o.out, out)
    end

    def contents(out)
      text = "\0".b * out.size
      out.pieces.each do |piece|
        next if piece.size == 0
        text[piece.addr - out.addr, piece.size] = piece.data || piece.obj.data.byteslice(piece.section.pos + piece.from, piece.size)
      end
      text
    end

    def number_of(s)
      s = start_symbol(home(s)) if s.name.nil?
      n = @numbers[s]
      raise Error, "internal: no number for #{s.name}" if n.nil?
      n
    end

    # A section's relocations, the last place first as the assembler writes them; what a pointer adds is in the text
    def relocations(out, text)
      table = "".b
      out.pieces.reverse_each do |piece|
        rels = piece.rels
        next if rels.nil?
        i = rels.size - 5
        while i >= 0
          place = piece.addr - out.addr + rels[i]
          type = rels[i + 1] & 15
          length = type == 0 || type == 7 ? rels[i + 1] >> 4 : 2
          s = rels[i + 2]
          add = rels[i + 3]
          from = rels[i + 4]
          add += s.value if s.name.nil?
          if type == 0
            relocation(table, place, 1, 0, length, from.name.nil? ? raise(Unsupported, "-r: a difference of places without names") : number_of(from)) unless from.nil?
            store(text, place, add, length)
          elsif add != 0
            relocation(table, place, 10, 0, 2, add & 0xffffff, 0)
          end
          relocation(table, place, type, PC_RELATIVE.include?(type) || (type == 7 && length == 2) ? 1 : 0, length, number_of(s))
          i -= 5
        end
      end
      table
    end

    def relocation(table, place, type, relative, length, number, external = 1)
      table << [place, number | relative << 24 | length << 25 | external << 27 | type << 28].pack("VV")
    end

    def store(text, at, v, length)
      if length == 3 then text[at, 8] = [v & 0xffffffffffffffff].pack("Q<")
      else text[at, 4] = [v & 0xffffffff].pack("V")
      end
    end

    # 32 bytes a function: its address, size and encoding, the personality, its exception table
    def fill_unwind(rows, texts, tables)
      text = texts[@compact.out.index - 1]
      table = tables[@compact.out.index - 1]
      (rows.size - 1).downto(0) do |i|
        piece, (place, size, encoding, personality, lsda, lsda_add) = rows[i]
        dwarf = encoding >> 24 & 15 == 3
        text[32 * i, 16] = [piece.addr + place, size, dwarf ? 0x03000000 : encoding].pack("Q<VV")
        unless lsda.nil? || dwarf
          text[32 * i + 24, 8] = [address(lsda) + lsda_add].pack("Q<")
          relocation(table, 32 * i + 24, 0, 0, 3, home(lsda).out.index, 0)
        end
        relocation(table, 32 * i + 16, 0, 0, 3, number_of(@globals[personality.name] || personality)) unless personality.nil? || dwarf
        relocation(table, 32 * i, 0, 0, 3, piece.out.index, 0)
      end
    end

    # The records' distances: to a function and its exception table as differences from __eh_frame's start, to the personality's GOT slot
    def fill_eh_frame(text, table)
      start = @numbers[start_symbol(@eh_piece)]
      @cies.each do |cie|
        text[cie.addr, cie.size] = cie.obj.data.byteslice(cie.pos, cie.size)
        next if cie.personality.nil?
        text[cie.addr + cie.personality_at, 4] = "\0\0\0\0"
        relocation(table, cie.addr + cie.personality_at, 7, 1, 2, number_of(@globals[cie.personality.name] || cie.personality))
      end
      @fdes.each do |fde|
        at = fde.addr
        text[at, fde.size] = fde.obj.data.byteslice(fde.pos, fde.size)
        text[at + 4, 4] = [at + 4 - fde.cie.addr].pack("V")
        distance(text, table, at + 8, fde.cie.width, fde.function, fde.offset, start)
        distance(text, table, at + fde.lsda_at, fde.cie.lsda_width, fde.lsda, fde.lsda_add, start) unless fde.lsda.nil?
      end
    end

    def distance(text, table, at, width, s, add, start)
      length = width == 8 ? 3 : 2
      add += s.value if s.name.nil?
      relocation(table, at, 1, 0, length, start)
      relocation(table, at, 0, 0, length, number_of(s))
      store(text, at, add - at, length)
    end
  end
end
