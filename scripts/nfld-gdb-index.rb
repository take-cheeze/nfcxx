# frozen_string_literal: true
# nfld's --gdb-index (docs/notes/nfld.md): a step over the output, once written, that appends .gdb_index (version 7) as mold
# builds it: the compilation units, their address ranges, and the names that .debug_gnu_pubnames and .debug_gnu_pubtypes give
# (-ggnu-pubnames). gdb trusts an index for every name, so none is written rather than one that lacks a unit's names.
module Nfld
  class Options
    attr_accessor :gdb_index
  end

  class GdbIndex
    class Skip < StandardError; end

    Unit = Struct.new(:offset, :size, :language, :ranges)

    def initialize(path)
      @path = path
    end

    def write
      @file = File.binread(@path)
      return if @file.byteslice(0, 4) != "\x7fELF".b
      read_sections
      return if @info.nil? || @info.empty?
      units = read_units
      names = read_names(units)
      append(table(units, names))
    rescue Skip => e
      $stderr.puts "nfld: warning: no .gdb_index: #{e.message}"
    end

    private

    def read_sections
      shoff = @file.byteslice(40, 8).unpack1("Q<")
      shnum, @shstrndx = @file.byteslice(60, 4).unpack("vv")
      raise Skip, "more than 65279 sections" if shnum == 0
      @sections = Array.new(shnum) { |i| @file.byteslice(shoff + 64 * i, 64).unpack(SHDR) }
      strings = @sections[@shstrndx]
      @shstr = @file.byteslice(strings[4], strings[5])
      @by_name = {}
      @sections.each { |s| @by_name[@shstr.byteslice(s[0], @shstr.index("\0", s[0]) - s[0])] = s }
      @info = section(".debug_info")
    end

    # A debug section's bytes, inflated if --compress-debug-sections made it so
    def section(name)
      s = @by_name[name]
      return nil if s.nil?
      return @file.byteslice(s[4], s[5]) if s[2] & 0x800 == 0 # (SHF_COMPRESSED)
      type, size = @file.byteslice(s[4], 16).unpack("Vx4Q<")
      return Zstd.new(@file, s[4] + 24, s[4] + s[5]).run if type == 2
      Inflate.new(@file, s[4] + 24, s[4] + s[5], size).run
    end

    def u8 = (@at += 1) && @data.getbyte(@at - 1)

    def uint(n)
      v = 0
      i = 0
      while i < n
        v |= @data.getbyte(@at + i) << 8 * i
        i += 1
      end
      @at += n
      v
    end

    # (a `while`: a `return` out of a `loop` block unwinds in compiled code, and this is read for every entry)
    def uleb
      v = 0
      shift = 0
      b = 128
      while b >= 128
        b = @data.getbyte(@at)
        @at += 1
        v |= (b & 127) << shift
        shift += 7
      end
      v
    end

    # abbreviation code -> [tag, [attribute, form, implicit value]...]
    def abbrevs(offset)
      @abbrevs[offset] ||= begin
        @data = @abbrev
        @at = offset
        table = {}
        loop do
          code = uleb
          break if code == 0
          uleb # (the tag)
          u8
          attributes = []
          loop do
            name = uleb
            form = uleb
            break if name == 0 && form == 0
            value = form == 0x21 ? uleb : nil # (implicit_const: an sleb, which only its bytes matter of here)
            attributes << [name, form, value]
          end
          table[code] = attributes
        end
        table
      end
    end

    FIXED = { 0x05 => 2, 0x06 => 4, 0x07 => 8, 0x0b => 1, 0x0c => 1, 0x0e => 4, 0x10 => 4, 0x11 => 1, 0x12 => 2, 0x13 => 4,
              0x14 => 8, 0x17 => 4, 0x19 => 0, 0x1c => 4, 0x1d => 4, 0x1e => 16, 0x1f => 4, 0x20 => 8, 0x24 => 8, 0x25 => 1,
              0x26 => 2, 0x27 => 3, 0x28 => 4, 0x29 => 1, 0x2a => 2, 0x2b => 3, 0x2c => 4 }.freeze

    # An attribute's value: a number where the form is one, else skipped
    def value_of(form, address_size)
      case form
      when 0x01 then uint(address_size)
      when 0x03 then skip(uint(2))
      when 0x04 then skip(uint(4))
      when 0x09, 0x18 then skip(uleb)
      when 0x0a then skip(u8)
      when 0x08
        skip(1) while @data.getbyte(@at) != 0
        skip(1)
      when 0x0d, 0x0f, 0x15, 0x1a, 0x1b, 0x22, 0x23, 0x1f01, 0x1f02 then uleb
      when 0x16 then value_of(uleb, address_size)
      when 0x21 then nil
      else
        n = FIXED[form]
        raise Skip, "a DWARF form 0x#{form.to_s(16)}" if n.nil?
        n > 8 ? skip(n) : uint(n)
      end
    end

    def skip(n)
      @at += n
      nil
    end

    def read_units
      @abbrev = section(".debug_abbrev")
      @addr = section(".debug_addr")
      @ranges = section(".debug_ranges")
      @rnglists = section(".debug_rnglists")
      @abbrevs = {}
      raise Skip, "DWARF 4 type units (.debug_types)" unless @by_name[".debug_types"].nil?
      units = []
      offset = 0
      while offset < @info.bytesize
        units << read_unit(offset)
        offset += units.last.size
      end
      units
    end

    def read_unit(offset)
      @data = @info
      @at = offset
      length = uint(4)
      raise Skip, "64-bit DWARF" if length == 0xffffffff
      size = length + 4
      version = uint(2)
      if version >= 5
        type = u8
        address_size = u8
        abbrev_offset = uint(4)
        raise Skip, "type units (-fdebug-types-section)" if type == 2 || type == 6
        skip(8) if type == 4 || type == 5 # (a split unit's skeleton)
      else
        abbrev_offset = uint(4)
        address_size = u8
      end
      at = @at
      attributes = abbrevs(abbrev_offset)
      @data = @info
      @at = at
      attributes = attributes[uleb]
      found = {}
      forms = {}
      attributes.to_a.each do |name, form, implicit|
        v = form == 0x21 ? implicit : value_of(form, address_size)
        found[name] = v
        forms[name] = form
      end
      Unit.new(offset, size, found[0x13], ranges_of(found, forms, address_size))
    end

    def indexed_address(found, index, address_size)
      base = found[0x73] || 8
      @addr.byteslice(base + index * address_size, address_size).unpack1(address_size == 8 ? "Q<" : "V")
    end

    def address_form?(form) = form == 0x01 || form == 0x1b || (form >= 0x29 && form <= 0x2c) || form == 0x1f01

    # [[low, high]...] of the unit's code, without the functions that the link dropped (their addresses are 0)
    def ranges_of(found, forms, address_size)
      low = found[0x11]
      low = indexed_address(found, low, address_size) if !low.nil? && forms[0x11] != 0x01
      list =
        if !found[0x55].nil?
          if forms[0x55] == 0x23 # (rnglistx: an index into the offsets after .debug_rnglists' header)
            base = found[0x74] || 12
            rnglist(found, base + @rnglists.byteslice(base + 4 * found[0x55], 4).unpack1("V"), low || 0, address_size)
          elsif !@rnglists.nil?
            rnglist(found, found[0x55], low || 0, address_size)
          else
            range_list(found[0x55], low || 0, address_size)
          end
        elsif !low.nil? && !found[0x12].nil?
          high = found[0x12]
          high = indexed_address(found, high, address_size) if address_form?(forms[0x12]) && forms[0x12] != 0x01
          [[low, address_form?(forms[0x12]) ? high : low + high]]
        else
          []
        end
      list.select { |from, to| from != 0 && from < to }
    end

    def range_list(offset, base, address_size)
      list = []
      @data = @ranges
      @at = offset
      all = (1 << 8 * address_size) - 1
      loop do
        from = uint(address_size)
        to = uint(address_size)
        break if from == 0 && to == 0
        if from == all then base = to
        elsif from != to then list << [base + from, base + to]
        end
      end
      list
    end

    def rnglist(found, offset, base, address_size)
      list = []
      @data = @rnglists
      @at = offset
      loop do
        case u8
        when 0 then break
        when 1 then base = indexed_address(found, uleb, address_size)
        when 2
          from = indexed_address(found, uleb, address_size)
          list << [from, indexed_address(found, uleb, address_size)]
        when 3
          from = indexed_address(found, uleb, address_size)
          list << [from, from + uleb]
        when 4
          from = uleb
          to = uleb
          list << [base + from, base + to] if base != 0
        when 5 then base = uint(address_size)
        when 6
          from = uint(address_size)
          list << [from, uint(address_size)]
        when 7
          from = uint(address_size)
          list << [from, from + uleb]
        else raise Skip, "a range list's entry"
        end
      end
      list
    end

    # name -> its CU vector's value (the unit's number, and the flags byte on top), or an Array of them: most names have one
    def read_names(units)
      number = {}
      units.each_with_index { |u, i| number[u.offset] = i }
      names = {}
      named = {}
      found = false
      [".debug_gnu_pubnames", ".debug_gnu_pubtypes"].each do |kind|
        data = section(kind)
        next if data.nil?
        found = true
        at = 0
        while at + 14 <= data.bytesize
          length, _, unit = data.byteslice(at, 10).unpack("VvV")
          raise Skip, "64-bit DWARF" if length == 0xffffffff
          stop = at + 4 + length
          index = number[unit]
          raise Skip, "#{kind} names no unit of .debug_info" if index.nil?
          named[index] = true
          at += 14
          while at + 4 <= stop
            die = data.byteslice(at, 4).unpack1("V")
            break if die == 0
            flags = data.getbyte(at + 4)
            finish = data.index("\0", at + 5)
            name = data.byteslice(at + 5, finish - at - 5)
            value = index | flags << 24
            seen = names[name]
            if seen.nil? then names[name] = value
            elsif seen.is_a?(Integer) then names[name] = [seen, value] if seen != value
            else seen << value
            end
            at = finish + 1
          end
          at = stop
        end
      end
      raise Skip, "no .debug_gnu_pubnames (compile with -ggnu-pubnames)" unless found
      units.each_with_index do |u, i|
        # (an assembler's unit has no names to give)
        next if named[i] || u.language == 0x8001 || u.ranges.empty?
        raise Skip, "a unit without -ggnu-pubnames at .debug_info 0x#{u.offset.to_s(16)}"
      end
      names
    end

    def hash_of(name)
      r = 0
      i = 0
      while i < name.bytesize
        c = name.getbyte(i)
        c += 32 if c >= 65 && c <= 90
        r = (r * 67 + c - 113) & 0xffffffff
        i += 1
      end
      r
    end

    def table(units, names)
      cus = "".b
      units.each { |u| cus << [u.offset, u.size].pack("Q<Q<") }
      addresses = "".b
      units.each_with_index { |u, i| u.ranges.each { |from, to| addresses << [from, to, i].pack("Q<Q<V") } }
      slots = 16
      slots *= 2 while slots * 3 < names.size * 4
      filled = Array.new(slots)
      vectors = "".b
      strings = "".b
      offsets = {} # the same vector is written once
      entries = names.keys.sort.map do |name|
        values = names[name]
        values = values.is_a?(Integer) ? [values] : values.uniq.sort
        at = offsets[values] ||= begin
          start = vectors.bytesize
          vectors << [values.size].pack("V") << values.pack("V*")
          start
        end
        [name, at]
      end
      entries.each do |name, vector|
        h = hash_of(name)
        slot = h & (slots - 1)
        step = ((h * 17) & (slots - 1)) | 1
        slot = (slot + step) & (slots - 1) until filled[slot].nil?
        filled[slot] = [vectors.bytesize + strings.bytesize, vector]
        strings << name << "\0".b
      end
      symbols = "".b
      filled.each { |entry| symbols << (entry.nil? ? [0, 0] : entry).pack("VV") }
      at = 24
      header = [7, at, at += cus.bytesize, at, at += addresses.bytesize, at + symbols.bytesize].pack("V6")
      header + cus + addresses + symbols + vectors + strings
    end

    # The output with .gdb_index at its end, its name in a new .shstrtab, and new section headers. Only what is new is written,
    # over the old section headers when they are the file's end: the rest of a large output is not copied.
    def append(data)
      shoff = @file.byteslice(40, 8).unpack1("Q<")
      base = shoff + 64 * @sections.size == @file.bytesize ? shoff : @file.bytesize
      tail = "\0".b * (-base % 4)
      index_at = base + tail.bytesize
      tail << data
      name_at = @shstr.bytesize
      names = @shstr + ".gdb_index\0".b
      strings = @sections[@shstrndx]
      strings[4] = base + tail.bytesize
      strings[5] = names.bytesize
      tail << names
      @sections << [name_at, SHT_PROGBITS, 0, 0, index_at, data.bytesize, 0, 0, 4, 0]
      tail << "\0".b * (-(base + tail.bytesize) % 8)
      heads = base + tail.bytesize
      @sections.each { |s| tail << s.pack(SHDR) }
      File.binwrite(@path, tail, base)
      File.binwrite(@path, [heads].pack("Q<"), 40)
      File.binwrite(@path, [@sections.size, @shstrndx].pack("vv"), 60)
    end
  end

  def self.add_gdb_index(o)
    return unless o.gdb_index && !o.relocatable && !o.binary && File.file?(o.out)
    GdbIndex.new(o.out).write
  end
end
