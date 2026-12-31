#!/usr/bin/env ruby
# nfld: a linker for ELF programs and shared libraries, x86-64 and AArch64 (docs/notes/nfld.md).
#
#   ruby scripts/nfld.rb [ld options] -o OUT FILE.o ARCHIVE.a -lNAME ...
#
# It takes the command line gcc and clang give ld (gcc -B scripts/nfld-bin ...). What it does not do is an error, not a guess:
# link-time optimization's objects, other machines, and what it does not know in a linker script (exit status 3).
#
# Linker scripts (-T) are nfld-script.rb's. What is AArch64's own is in nfld-aarch64.rb and RISC-V's in nfld-riscv.rb; the linker for
# macOS is nfld-macho.rb and nfld-macho-link.rb.
#
# The steps, each a method of Linker#link: read the inputs (an archive member only when it defines a name that is undefined),
# hide and version the names (Names), drop the sections nothing uses (collect_garbage, --gc-sections), lay the live input sections out in output sections (assign, layout), scan the relocations for what needs a GOT slot, a PLT
# entry, a copy or a relocation of the dynamic linker's, make the tables of those (synthesize), give addresses, copy the
# sections and apply the relocations, write the file.

require "digest"

module Nfld
  class Error < StandardError; end

  # What nfld does not do and another linker may: exit status 3, on which scripts/nfld-or-ld/ld runs the system's
  class Unsupported < Error; end

  SHF_WRITE = 1
  SHF_STRINGS = 0x30 # (SHF_MERGE and SHF_STRINGS)
  SHF_ALLOC = 2
  SHF_EXEC = 4
  SHF_TLS = 0x400
  SHF_LINK_ORDER = 0x80
  SHF_COMPRESSED = 0x800
  SHF_GNU_RETAIN = 0x200000
  SHF_EXCLUDE = 0x80000000
  SHT_PROGBITS = 1
  SHT_RELA = 4
  SHT_NOTE = 7
  SHT_NOBITS = 8
  SHT_INIT_ARRAY = 14
  SHT_FINI_ARRAY = 15
  SHT_PREINIT_ARRAY = 16
  SHT_GROUP = 17
  SHT_RELR = 19
  SHT_UNWIND = 0x70000001
  STT_SECTION = 3
  STT_FILE = 4
  STT_TLS = 6
  STT_IFUNC = 10
  SHN_ABS = 0xfff1
  SHN_COMMON = 0xfff2
  SHN_XINDEX = 0xffff
  SHT_SYMTAB_SHNDX = 18

  X86_64 = 62 # (e_machine)
  AARCH64 = 183
  RISCV = 243
  MACHINES = { X86_64 => "x86-64", AARCH64 => "AArch64", RISCV => "riscv64" }.freeze

  PAGE = 0x1000
  BASE = 0x400000

  def self.align(n, a) = a > 1 ? (n + a - 1) / a * a : n

  # A word as a number that can be negative (an absolute symbol's value)
  def self.signed(v) = v >> 63 == 0 ? v : v - 0x10000000000000000

  # An input file's section that goes to the output. addr is its place once the layout is made.
  class Section
    attr_accessor :obj, :name, :type, :flags, :size, :align, :pos, :rela, :out, :addr, :live, :records, :data,
                  :group, :followers, :functions, :packed, :marked, :strings, :sources, :entsize

    def initialize(obj, name, type, flags, size, align, pos)
      @obj = obj
      @name = name
      @type = type
      @flags = flags
      @size = size
      @align = align < 1 ? 1 : align
      @pos = pos        # of its bytes in obj.data
      @rela = nil       # [position, bytes] of its relocations
      @out = nil
      @addr = 0
      @live = true
      @records = nil    # .eh_frame: its records (EhRecord)
      @data = nil       # bytes of the linker's own (a GOT)
      @packed = 0       # SHF_COMPRESSED: its bytes in the file (size is what they hold)
      @group = nil      # --gc-sections: the sections of its COMDAT group,
      @followers = nil  # those that are kept when it is (SHF_LINK_ORDER),
      @functions = nil  # and .eh_frame's records about it: [section, record]
      @marked = false
      @strings = nil    # its strings' places in the merged section, which this one's addr is the start of (StringPlaces),
      @sources = nil    # and the merged section's inputs
      @entsize = 0      # (sh_entsize: the size of what a SHF_MERGE section is made of)
    end
  end

  # Where the strings of a merged input went: a place inside one goes with its start
  # Where the string of n-byte characters at `at` ends
  def self.wide_end(text, at, n)
    loop do
      zero = true
      n.times { |i| zero = false if text.getbyte(at + i) != 0 }
      at += n
      return at if zero
    end
  end

  class StringPlaces
    attr_reader :table, :news

    def initialize
      @from = [] # (in order)
      @to = []
      @near = [] # for each 32 bytes of the input: the last string that starts before them or with them
      @packed = nil
      @table = nil # the compiled linker's: each string's start and place as the table of nfld-codec.c gave them,
      @news = nil  # and the places of the strings that the section's thread found new (NfldCodec.strs_place)
    end

    # The places as the table gave them (Linker#merge_native): nothing is read again or unpacked, in any process.
    def looked_up(table, news)
      @table = table
      @news = news
      self
    end

    # The same from what another process found (Linker#new_strings): a word of 32 bits for each string of the section, its
    # place, or NEW and which of `places` it has. Where the strings start is read from the section again when a place is first
    # asked for, which is in the processes that write the output: the one that lays it out neither waits for it nor is sent it.
    NEW = 0x80000000

    def packed(section, unit, constants, words, places)
      @packed = [section, unit, constants, words, places]
      self
    end

    def unpack
      s, unit, constants, words, places = @packed
      @packed = nil
      text = s.obj.bytes(s)
      to = words.unpack("V*")
      from = @from
      near = @near
      at = 0
      k = 0
      while at < s.size
        near << k - 1 while 32 * near.size < at
        from << at
        to[k] = places[to[k] - NEW] if to[k] >= NEW
        k += 1
        at = constants ? at + unit : unit == 1 ? text.index("\0", at) + 1 : Nfld.wide_end(text, at, unit)
      end
      @to = to
    end

    def add(from, to)
      @near << @from.size - 1 while 32 * @near.size < from
      @from << from
      @to << to
    end

    # Where the input's byte `at` is in the merged section. (A method with a name: mrbbc binds a send of it to this
    # method, where `[]` goes the way of every index, which looks the method up by name at each call.)
    def merged_at(at)
      return NfldCodec.strs_place(@table, @news, at) unless @table.nil?
      unpack unless @packed.nil?
      i = @near[at >> 5] || @from.size - 1
      last = @from.size - 1
      i += 1 while i < last && @from[i + 1] <= at
      @to[i] + at - @from[i]
    end
  end

  class OutSection
    attr_accessor :name, :type, :flags, :align, :size, :addr, :pos, :inputs, :rank, :index, :entsize, :link, :info

    def initialize(name, type, flags, rank)
      @name = name
      @type = type
      @flags = flags
      @rank = rank
      @align = 1
      @size = 0
      @addr = 0
      @pos = 0
      @inputs = []
      @index = 0
      @entsize = 0
      @link = nil       # (the name of the section sh_link gives)
      @info = 0
    end
  end

  # A symbol: a global one, shared by every file that names it, or a file's own. kind: 0 undefined, 1 an archive member's (not
  # read), 2 a shared library's, 3 weak, 4 common, 5 defined.
  UNDEF = 0
  LAZY = 1
  SHARED = 2
  WEAK = 3
  COMMON = 4
  STRONG = 5
  class Symbol_
    attr_accessor :name, :kind, :section, :value, :size, :type, :other, :obj, :got, :gottp, :plt, :weak_ref, :archive, :member, :linker,
                  :gd, :canonical, :pcs, :file, :version, :wanted, :copied, :dyn, :unique, :desc, :defined_version, :listed, :assigned,
                  :linked_by_script

    def initialize(name)
      @name = name
      @kind = UNDEF
      @section = nil    # nil: an absolute value
      @value = 0
      @size = 0
      @type = 0
      @other = 0
      @obj = nil
      @got = -1
      @gottp = -1
      @plt = -1
      @weak_ref = true  # (undefined: every reference is weak)
      @archive = nil
      @member = 0
      @linker = false   # (defined by the linker: an address, though of no section)
      @gd = -1          # (the first of the two GOT slots of a TLSGD sequence)
      @canonical = false # (its address in the program is its PLT entry's)
      @pcs = false       # (STO_AARCH64_VARIANT_PCS: a function that keeps more registers than others)
      @file = nil       # the shared library it comes from, with the version there
      @version = nil
      @wanted = false   # (undefined in a shared library)
      @copied = false   # (a shared library's data that the program has a copy of)
      @dyn = -1         # its place in .dynsym; 0 until there is one
      @unique = false
      @desc = -1        # (the first of the two GOT slots of a TLSDESC sequence)
      @listed = false   # (a --dynamic-list names it)
      @assigned = false # (a --defsym defines it,
      @linked_by_script = false # or a linker script)
      @defined_version = nil # the output's version of it (a version script's, or .symver's)
    end

    # The name without its version (foo@VERS_1)
    def plain_name
      at = @name.index("@")
      at.nil? ? @name : @name.byteslice(0, at)
    end
  end

  # Compiled by mrbbc, a word of a file's symbol table is read where it is (WORD_LOAD), so no Array of the table's words is
  # made, which was much of the new memory of reading a file; CRuby is quicker with the Array.
  SYMBOLS_IN_PLACE = !defined?(RubyVM)

  class EhRecord
    attr_accessor :pos, :size, :cie, :new_pos, :live, :rel_from, :rel_to

    def initialize(pos, size, cie)
      @pos = pos
      @size = size
      @cie = cie        # nil for a CIE
      @new_pos = 0
      @live = false
      @rel_from = 0
      @rel_to = 0
    end
  end

  # An object file: bytes [base, base + size) of data, which is the whole archive for a member of one.
  class ObjectFile
    attr_reader :name, :data, :base, :machine, :sections, :symtab, :symtab_at, :nsyms, :symbols, :first_global, :addresses, :debug_addresses, :groups
    attr_reader :strtab # (where the symbols' names are in data)
    attr_accessor :exec_stack, :archive, :features, :from_path # (a thin archive's member's file)
    attr_reader :elf_flags, :rv32

    def initialize(name, data, base, size)
      @name = name
      @data = data
      @base = base
      @size = size
      @exec_stack = false
      @archive = nil # (the name of the archive it is a member of)
      @tables = nil
      @tree_symbols = nil
      @groups = []   # its COMDAT groups: [the number of the symbol that names it, its sections]
      @addresses = [] # (of its symbols by number, as relocations ask for them)
      @debug_addresses = [] # (the same for what is not loaded, where a dropped function's is DROPPED)
      @rv32 = Elf32.object?(data, base, size)
      if @rv32
        @data = Elf32.widen(name, data, base, size)
        @base = base = 0
        @size = size = @data.bytesize
        data = @data
      end
      raise Error, "#{name}: not an ELF file" unless size >= 64 && data.byteslice(base, 4) == "\x7fELF".b
      @machine = data.getbyte(base + 4) == 2 && data.getbyte(base + 5) == 1 ? u16(18) : 0 # (0: of 32 bits, or big-endian)
      @elf_flags = u16(48) # (RISC-V: compressed instructions 1, the float ABI 6, RVE 8, TSO 16)
      raise Error, "#{name}: not a relocatable object (type #{u16(16)})" if @machine != 0 && u16(16) != 1
    end

    def u16(at) = @data.getbyte(@base + at) | @data.getbyte(@base + at + 1) << 8

    # The 32-bit word at a place in data
    def word_at(at) = @data.byteslice(at, 4).unpack1("V")

    def cstring(at)
      stop = @data.index("\0", at)
      @data.byteslice(at, stop - at)
    end

    # Compiled by mrbbc, a word of the symbol table is read where it is in the file (SYMBOLS_IN_PLACE), so the table is not
    # unpacked into an Array of three words a symbol: symtab is then nil, and symbol i is the 24 bytes at symtab_at + 24 * i.
    # (Not for RISC-V, whose relaxation changes values and sizes: unpack_symbols.) A loop over the symbols reads the words
    # itself, as a call a word costs more than the read.

    # The first two of the three words of symbol i: its name's place, type, binding, visibility and section (bits 0, 32, 36,
    # 40 and 48), and its value (the third is its size)
    def sym_word(i)
      table = @symtab
      table.nil? ? @data.byteslice(@symtab_at + 24 * i, 8).unpack1("Q<") : table[3 * i]
    end

    def sym_value(i)
      table = @symtab
      table.nil? ? @data.byteslice(@symtab_at + 24 * i + 8, 8).unpack1("Q<") : table[3 * i + 1]
    end

    # The table as an Array that can be changed, which is then what is read
    def unpack_symbols = @symtab ||= @data.byteslice(@symtab_at, 24 * @nsyms).unpack("Q<*")

    def symbol_name(i) = name_at(sym_word(i))

    # The name of the symbol whose first word is w
    def name_at(w)
      at = @strtab + (w & 0xffffffff)
      @data.byteslice(at, @data.index("\0", at) - at)
    end

    # Whether the symbol whose first word is w has no name (0), or a compiler's label's, .L (1), read where it is: else 2
    def name_kind(w)
      at = @strtab + (w & 0xffffffff)
      first = @data.getbyte(at)
      first == 0 ? 0 : first == 46 && @data.getbyte(at + 1) == 76 ? 1 : 2
    end

    # Its name and its archive's as a linker script's patterns see them: a member's is its own
    def script_name = @archive.nil? ? @name : @name[/\((.*)\)\z/m, 1]
    def script_archive = @archive.nil? ? "" : @name[/\A(.*)\(.*\)\z/m, 1]

    # The sections and symbols; groups: the names of the COMDAT groups taken so far, which are in `table` instead when the
    # compiled linker has one (NfldCodec.names_new).
    def read(groups, table = nil)
      shoff = @data.byteslice(@base + 40, 8).unpack1("Q<")
      num = u16(60)
      strings = u16(62)
      # (with 0xff00 sections or more the header has no room for their number: section 0 has it, and which holds the names)
      if shoff != 0 && shoff + 64 <= @size
        num = @data.byteslice(@base + shoff + 32, 8).unpack1("Q<") if num == 0
        strings = @data.byteslice(@base + shoff + 40, 4).unpack1("V") if strings == SHN_XINDEX
      end
      raise Error, "#{@name}: no sections" if num == 0
      raise Error, "#{@name}: its sections are outside the file" if shoff + 64 * num > @size
      # (eight words a section, which are read where they are when the symbols are: a C++ object has more sections than symbols)
      heads = SYMBOLS_IN_PLACE ? nil : @data.byteslice(@base + shoff, 64 * num).unpack("Q<*")
      first = @base + shoff
      data = @data
      raise Error, "#{@name}: the section of its sections' names is outside the file" if strings >= num
      names = @base + (heads.nil? ? data.byteslice(first + 64 * strings + 24, 8).unpack1("Q<") : heads[8 * strings + 3])
      @sections = Array.new(num)
      @symtab = SYMBOLS_IN_PLACE ? nil : []
      @symtab_at = 0
      @nsyms = 0
      @first_global = 0
      group_heads = []
      relas = []
      ordered = []
      i = 1
      while i < num
        h = 8 * i
        at = first + 64 * i
        if heads.nil?
          name_off = data.byteslice(at, 4).unpack1("V")
          type = data.byteslice(at + 4, 4).unpack1("V")
          flags = data.byteslice(at + 8, 8).unpack1("Q<")
          pos = @base + data.byteslice(at + 24, 8).unpack1("Q<")
          size = data.byteslice(at + 32, 8).unpack1("Q<")
          link = data.byteslice(at + 40, 4).unpack1("V")
          info = data.byteslice(at + 44, 4).unpack1("V")
        else
          name_off = heads[h] & 0xffffffff
          type = heads[h] >> 32
          flags = heads[h + 1]
          pos = @base + heads[h + 3]
          size = heads[h + 4]
          link = heads[h + 5] & 0xffffffff
          info = heads[h + 5] >> 32
        end
        raise Error, "#{@name}: section #{i} is outside the file" if type != SHT_NOBITS && pos - @base + size > @size
        case type
        when 0, 3 # (none, a string table)
        when 2
          @symtab_at = pos
          @nsyms = size / 24
          @symtab = nil
          # (RISC-V's relocations name nearly every symbol, a label at every other instruction: the Array, made in one go, is
          # quicker than as many reads all over the file, and relaxation needs it anyway)
          unpack_symbols unless SYMBOLS_IN_PLACE && @machine != RISCV
          @first_global = info
          raise Error, "#{@name}: the section of its symbols' names is outside the file" if link >= num
          @strtab = @base + (heads.nil? ? data.byteslice(first + 64 * link + 24, 8).unpack1("Q<") : heads[8 * link + 3])
        when SHT_RELA then relas << info << pos << size
        when 9 then raise Unsupported, "#{@name}: SHT_REL relocations"
        when SHT_SYMTAB_SHNDX then @xindex = @data.byteslice(pos, size).unpack("V*")
        when SHT_GROUP then group_heads << pos << size << info
        else
          name = cstring(names + name_off)
          if name == ".note.GNU-stack"
            @exec_stack = true if flags & SHF_EXEC != 0
          elsif !@tables.nil? && name.start_with?(".gnu.lto_.symtab.") then @tables << [name.byteslice(17, name.bytesize), pos, size]
          elsif !@tables.nil? && name.start_with?(".gnu.offload_lto_") then raise Unsupported, "#{@name}: code for an accelerator"
          elsif name.start_with?(".gnu.lto_.lto.") && size > 4 && @data.getbyte(pos + 4) != 0 && @tables.nil?
            raise Unsupported, "#{@name}: an object of link-time optimization (gcc -flto), which has no code: compile it without -flto or " \
                         "with -ffat-lto-objects"
          elsif name == ".note.gnu.property"
            @features = read_features(pos, size) if @machine == AARCH64
          elsif flags & SHF_EXCLUDE == 0 && type != 0x6fff4c03 && !(type == 0x70000003 && @machine == RISCV) # (.llvm_addrsig, .riscv.attributes)
            s = Section.new(self, name, type, flags, size, heads.nil? ? data.byteslice(at + 48, 8).unpack1("Q<") : heads[h + 6], pos)
            s.entsize = heads.nil? ? data.byteslice(at + 56, 8).unpack1("Q<") : heads[h + 7]
            @sections[i] = s
            ordered << s << link if flags & SHF_LINK_ORDER != 0 && link != 0
            if flags & SHF_COMPRESSED != 0
              kind, _, s.size, s.align = @data.byteslice(pos, 24).unpack("VVQ<Q<")
              raise Unsupported, "#{@name}: section #{name} is compressed with method #{kind}, not zlib or zstd" if kind != 1 && kind != 2
              s.flags = flags & ~SHF_COMPRESSED
              s.packed = size
            end
          end
        end
        i += 1
      end
      return @symbols = [] unless @tables.nil? || @tables.empty? # (gcc makes its code: nfld-lto.rb)
      @symbols = Array.new(@nsyms)
      take_groups(group_heads, groups, table)
      k = 0
      while k < relas.size
        s = @sections[relas[k]]
        s.rela = [relas[k + 1], relas[k + 2]] if !s.nil? && relas[k + 2] > 0
        k += 3
      end
      k = 0
      while k < ordered.size
        of = @sections[ordered[k + 1]]
        (of.followers ||= []) << ordered[k] unless of.nil?
        k += 2
      end
    end

    # GNU_PROPERTY_AARCH64_FEATURE_1_AND of a .note.gnu.property: 1 for BTI, 2 for PAC, 4 for GCS
    def read_features(pos, size)
      name, length, type = @data.byteslice(pos, 12).unpack("V3")
      return 0 if size < 16 || name != 4 || type != 5 || length > size - 16
      at = pos + 16
      last = at + length
      while at + 12 <= last
        kind, bytes, value = @data.byteslice(at, 12).unpack("V3")
        return value if kind == 0xc0000000 && bytes == 4
        at += 8 + Nfld.align(bytes, 8)
      end
      0
    end

    # The number of the section of symbol i, whose word is w: one past 0xfeff is in a table of its own
    def section_index(i, w)
      shndx = w >> 48
      shndx == SHN_XINDEX ? @xindex[i] : shndx
    end

    # A section's bytes
    def bytes(s)
      return @data.byteslice(s.pos, s.size) if s.packed == 0
      zstd = @data.getbyte(s.pos) == 2 # (the compression header's method)
      text = zstd ? Zstd.new(@data, s.pos + 24, s.pos + s.packed).run : Inflate.new(@data, s.pos + 24, s.pos + s.packed, s.size).run
      raise Error, "#{@name}: section #{s.name}: its #{zstd ? "zstd" : "zlib"} data is damaged" if text.nil?
      raise Error, "#{@name}: section #{s.name} is #{text.bytesize} bytes, not #{s.size}" if text.bytesize != s.size
      text
    end

    # (what is not made of whole strings is left alone; a compressed one's bytes are not known yet)
    def ends_in_zero?(s) = s.packed > 0 || @data.getbyte(s.pos + s.size - 1) == 0

    # A COMDAT group whose name another file's group had is dropped with its sections.
    # (a group's words, a flag and its sections' numbers, are read where they are: most groups of a C++ program are dropped)
    # (with a table the name is looked up, and put there, where it is in the file: no String is made of it)
    def take_groups(heads, groups, table)
      n = 0
      while n < heads.size
        at = heads[n]
        stop = at + heads[n + 1] - 3 # (of the whole words)
        sym = heads[n + 2]
        n += 3
        next if word_at(at) & 1 == 0
        at += 4
        place = @strtab + (sym_word(sym) & 0xffffffff)
        if !table.nil? && @data.getbyte(place) != 0
          taken = NfldCodec.names_add(table, @data, place) < 0
        else
          name = symbol_name(sym)
          if name.empty? # (a section symbol names the group by its section)
            sec = @sections[section_index(sym, sym_word(sym))]
            name = sec.nil? ? "" : sec.name
          end
          taken = table.nil? ? groups.key?(name) : NfldCodec.names_add(table, name, 0) < 0
          groups[name] = true if table.nil? && !taken
        end
        if taken
          while at < stop
            s = @sections[word_at(at)]
            s.live = false unless s.nil?
            at += 4
          end
        else
          members = []
          while at < stop
            s = @sections[word_at(at)]
            members << s unless s.nil?
            at += 4
          end
          members.each { |s| s.group = members }
          @groups << [sym, members]
        end
      end
    end

    # Whether the file's own symbol i is of a section that was dropped (symbol(i).kind is then UNDEF) and no Symbol_ was made
    # for it yet: .eh_frame has a record for each function, and most of those of a C++ file are in groups of which another
    # file's was kept, so nothing but that record names them (split_eh_frame, scan_object).
    def dropped?(i)
      return false unless @symbols[i].nil?
      w = sym_word(i)
      shndx = w >> 48
      return false if shndx == 0 || shndx == SHN_ABS
      section = @sections[section_index(i, w)]
      section.nil? || !section.live
    end

    # The file's own symbol i (a global's is put in symbols when the file is read)
    def symbol(i)
      s = @symbols[i]
      return s unless s.nil?
      table = @symtab
      if table.nil?
        at = @symtab_at + 24 * i
        w = @data.byteslice(at, 8).unpack1("Q<")
        value = @data.byteslice(at + 8, 8).unpack1("Q<")
        size = @data.byteslice(at + 16, 8).unpack1("Q<")
      else
        w = table[3 * i]
        value = table[3 * i + 1]
        size = table[3 * i + 2]
      end
      s = Symbol_.new(nil)
      s.obj = self
      s.type = w >> 32 & 15
      s.value = value
      s.size = size
      shndx = w >> 48
      if shndx == SHN_ABS
        s.kind = STRONG
        s.value = Nfld.signed(s.value)
      elsif shndx != 0
        s.section = @sections[section_index(i, w)]
        s.kind = s.section.nil? || !s.section.live ? UNDEF : STRONG
        s.weak_ref = false
      end
      @symbols[i] = s
    end
  end

  # A shared library: the names it defines and the ones it leaves undefined.
  # A link uses few of a library's names (a tenth of libstdc++'s 6000 is many), so the names it defines are not listed when
  # it is read: one is looked up in the library's own table, DT_GNU_HASH, as the loader does (find, NfldCodec.dso_find), and
  # only what it leaves undefined is listed, which that table puts before the rest. A library without the table, or with one
  # that does not split its symbols so, has its names listed and looked up in a Hash, as every library has under CRuby
  # (list). (Listing them all, and telling the linker of each, was a quarter of the time of reading a C++ link's files.)
  class SharedFile
    attr_reader :name, :machine, :soname, :defined, :undefined, :needed, :runpath, :required, :data, :place
    attr_accessor :as_needed, :used, :version_ids

    def initialize(name, data)
      @name = name
      @soname = File.basename(name)
      @as_needed = false
      @used = false
      @names = nil      # by symbol: its name, nil for one that is no default definition (names)
      @undefined = []   # names,
      @required = []    # and those that are no weak ones
      @needed = []      # the libraries it needs, and where it says they are
      @runpath = ""
      @hidden = nil     # [name@version, symbol] of the definitions that are not the default ones (hidden)
      @version_ids = {} # version name -> its number in the output's .gnu.version_r
      @by_value = nil
      @by_name = nil    # without DT_GNU_HASH: name -> the symbol of its default definition
      @hidden_by_name = nil # name@version -> symbol
      @machine = data.getbyte(4) == 2 && data.getbyte(5) == 1 ? data.byteslice(18, 2).unpack1("v") : 0
      return if @machine == 0
      shoff = data.byteslice(40, 8).unpack1("Q<")
      num = data.byteslice(60, 2).unpack1("v")
      raise Unsupported, "#{name}: a shared library without section headers" if num == 0 || shoff + 64 * num > data.bytesize
      heads = data.byteslice(shoff, 64 * num).unpack("Q<*")
      part = {}
      num.times { |i| part[heads[8 * i] >> 32] = 8 * i }
      bytes = ->(h) { data.byteslice(heads[h + 3], heads[h + 4]) }
      raise Error, "#{name}: a shared library without .dynsym" if part[11].nil?
      @strings_at = heads[8 * (heads[part[11] + 5] & 0xffffffff) + 3]
      strings = bytes.(8 * (heads[part[11] + 5] & 0xffffffff))
      string = ->(at) { strings.byteslice(at, strings.index("\0", at) - at) }
      @strings = strings
      unless part[6].nil?
        bytes.(part[6]).unpack("q<*").each_slice(2) do |tag, v|
          case tag
          when 14 then @soname = string.(v)
          when 1 then @needed << string.(v)
          when 15, 29 then @runpath = string.(v)
          end
        end
      end
      # (the symbols' words are read where they are, as an object's: SYMBOLS_IN_PLACE)
      @data = data
      @syms_at = heads[part[11] + 3]
      size = heads[part[11] + 4]
      size = data.bytesize - @syms_at if @syms_at + size > data.bytesize
      @syms = SYMBOLS_IN_PLACE ? nil : data.byteslice(@syms_at, size).unpack("Q<*")
      @versym_at = part[0x6fffffff].nil? ? -1 : heads[part[0x6fffffff] + 3]
      @versym_size = part[0x6fffffff].nil? ? 0 : heads[part[0x6fffffff] + 4]
      defs = []
      read_verdef(bytes.(part[0x6ffffffd]), string, defs) unless part[0x6ffffffd].nil?
      @defs = defs      # by a version's number: its name
      @defined = defs.compact
      @count = size / 24
      # (the symbols before `first` are the undefined ones, the rest are in the table: dso_split says whether that holds)
      @hash_at = part[0x6ffffff6].nil? ? -1 : heads[part[0x6ffffff6] + 3]
      first = @hash_at < 0 ? nil : NfldCodec.dso_split(data, @hash_at, @syms_at, @count)
      if first.nil? || first < 0
        @hash_at = -1
        list
      else
        list_undefined(first)
      end
      # (what NfldCodec.dso_find reads of the library: five words, the first -1 without the table)
      @place = [@hash_at, @syms_at, @count, @strings_at, @versym_at].pack("q<5")
      @datas = [data]
    end

    # The names of the symbols before `stop` that the library leaves undefined
    def list_undefined(stop)
      i = 1
      while i < stop
        w = sym_word(i)
        if w >> 36 & 15 != 0 && w >> 48 == 0
          text = string(w & 0xffffffff)
          @undefined << text
          @required << text if w >> 36 & 15 == 1
        end
        i += 1
      end
    end

    def string(at) = @strings.byteslice(at, @strings.index("\0", at) - at)

    # The number of symbol i's version (1: the library has none, and the symbol is seen)
    def versym(i) = @versym_at < 0 || 2 * i + 2 > @versym_size ? (@versym_at < 0 ? 1 : nil) : @data.byteslice(@versym_at + 2 * i, 2).unpack1("v")

    # Every symbol's name: names and hidden, and with no table to look a name up in, undefined and required too
    def list
      @names = []
      @hidden = []
      all = @hash_at < 0
      i = 1
      while i < @count
        w = sym_word(i)
        if w >> 36 & 15 != 0
          if w >> 48 == 0
            if all
              text = string(w & 0xffffffff)
              @undefined << text
              @required << text if w >> 36 & 15 == 1
            end
          else
            v = versym(i)
            if v & 0x8000 != 0 then @hidden << ["#{string(w & 0xffffffff)}@#{@defs[v & 0x7fff]}", i]
            else @names[i] = default_name(i)
            end
          end
        end
        i += 1
      end
    end

    # The name of symbol i when it is a default definition of the library, or nil
    def default_name(i)
      w = sym_word(i)
      return nil if w >> 36 & 15 == 0 || w >> 48 == 0
      v = versym(i)
      return nil if v & 0x8000 != 0 || v == 0
      text = string(w & 0xffffffff)
      # (old linkers' libraries have an _end of their own; most names are too long to be looked up)
      text.bytesize <= Linker::LINKER_SYMBOL_BYTES && Linker::LINKER_SYMBOLS.key?(text) ? nil : text
    end

    # By symbol: its name, nil for one that is no default definition
    def names
      list if @names.nil?
      @names
    end

    # [name@version, symbol] of the definitions that are not the default ones
    def hidden
      list if @hidden.nil?
      @hidden
    end

    # The name of symbol i's version, or nil
    def version(i) = @defs[versym(i) & 0x7fff]

    # The symbol that is the default definition of a name, or -1: the first of them
    def find(name)
      return find_listed(name) if @hash_at < 0
      return -1 if name.bytesize <= Linker::LINKER_SYMBOL_BYTES && Linker::LINKER_SYMBOLS.key?(name)
      NfldCodec.dso_find(@datas, @place, 0, name)
    end

    # The same from the list of the names, for a library without the table
    def find_listed(name)
      if @by_name.nil?
        @by_name = {}
        names.each_with_index { |text, i| @by_name[text] ||= i unless text.nil? }
      end
      @by_name[name] || -1
    end

    # The symbol that defines name@version and is not the default one, or -1 (few files ask for one: the names are listed then)
    def find_hidden(name)
      if @hidden_by_name.nil?
        @hidden_by_name = {}
        hidden.each { |text, i| @hidden_by_name[text] ||= i }
      end
      @hidden_by_name[name] || -1
    end

    def read_verdef(data, string, defs)
      at = 0
      loop do
        _, flags, index, _, _, aux, following = data.byteslice(at, 20).unpack("vvvvVVV")
        defs[index] = string.(data.byteslice(at + aux, 4).unpack1("V")) if flags & 1 == 0 # (1: the library's own name)
        break if following == 0
        at += following
      end
    end

    # The first word of symbol i: its name's place, type, binding, visibility and section (bits 0, 32, 36, 40 and 48)
    def sym_word(i)
      table = @syms
      table.nil? ? @data.byteslice(@syms_at + 24 * i, 8).unpack1("Q<") : table[3 * i]
    end

    def value(i)
      table = @syms
      table.nil? ? @data.byteslice(@syms_at + 24 * i + 8, 8).unpack1("Q<") : table[3 * i + 1]
    end

    def size(i)
      table = @syms
      table.nil? ? @data.byteslice(@syms_at + 24 * i + 16, 8).unpack1("Q<") : table[3 * i + 2]
    end

    def type(i) = sym_word(i) >> 32 & 15
    def pcs(i) = sym_word(i) >> 47 & 1 == 1

    # The names of the data at an address (environ, __environ and _environ)
    def names_at(value)
      if @hash_at >= 0 && value >> 63 == 0 # (the symbols are looked through where they are: few addresses are asked for)
        found = []
        i = 0
        while (i = NfldCodec.dso_at(@data, @syms_at, @count, value, i + 1)) >= 0
          name = default_name(i)
          found << name if !name.nil? && type(i) != STT_TLS
        end
        return found
      end
      if @by_value.nil?
        @by_value = {}
        names.each_with_index { |name, i| (@by_value[value(i)] ||= []) << name if !name.nil? && type(i) != STT_TLS }
      end
      @by_value[value] || []
    end
  end

  # An object between --start-lib and --end-lib: read when a name that it defines is needed, as an archive's member is
  class LazyObject
    attr_reader :name

    def initialize(name, data)
      @name = name
      @data = data
      @read = false
    end

    def each_name
      object = ObjectFile.new(@name, @data, 0, @data.bytesize)
      object.read({})
      i = object.first_global
      while i < object.nsyms
        yield object.symbol_name(i), 0 unless object.sym_word(i) >> 48 == 0
        i += 1
      end
    end

    def member(_at)
      return nil if @read
      @read = true
      ObjectFile.new(@name, @data, 0, @data.bytesize)
    end
  end

  class Archive
    attr_reader :name, :data

    def initialize(name, data)
      @name = name
      @data = data
      @long = nil
      @read = {}
      @thin = data.start_with?("!<thin>\n") # (the members are files beside it)
    end

    def header(at)
      size = @data.byteslice(at + 48, 10).to_i
      [@data.byteslice(at, 16).rstrip, at + 60, size]
    end

    def index?(name) = name == "/" || name == "/SYM64/" || name == "//"

    # Each name of the archive's index with its member's place; the index is the first member ("/", or "/SYM64/").
    def each_name
      at = 8
      index = nil
      while at < @data.bytesize
        name, pos, size = header(at)
        index = [name, pos, size] if name == "/" || name == "/SYM64/"
        @long = pos if name == "//"
        break unless name == "/" || name == "/SYM64/" || name == "//"
        at = pos + size + (size & 1)
      end
      return if at >= @data.bytesize && index.nil?
      raise Error, "#{@name}: the archive has no index (run ranlib)" if index.nil?
      wide = index[0] == "/SYM64/"
      n = @data.byteslice(index[1], wide ? 8 : 4).unpack1(wide ? "Q>" : "N")
      word = wide ? 8 : 4
      places = @data.byteslice(index[1] + word, n * word).unpack(wide ? "Q>*" : "N*")
      from = index[1] + word * (n + 1)
      names = @data.byteslice(from, index[1] + index[2] - from).split("\0")
      places.each_with_index { |place, i| yield names[i], place }
    end

    # Every member's place, for --whole-archive
    def each_member
      at = 8
      while at < @data.bytesize
        name, pos, size = header(at)
        yield at unless index?(name)
        @long = pos if name == "//"
        at = pos + (@thin && !index?(name) ? 0 : size + (size & 1))
      end
    end

    # The member at a place, or nil when it was read before
    def member(at)
      return nil if @read.key?(at)
      @read[at] = true
      name, pos, size = header(at)
      if name.start_with?("/")
        from = @long + name.byteslice(1, 15).to_i
        name = @data.byteslice(from, @data.index("\n", from) - from)
      end
      name = name.delete_suffix("/")
      data = @data
      if @thin
        path = name.start_with?("/") ? name : File.join(File.dirname(@name), name)
        raise Error, "#{@name}: cannot open its member #{path}" unless File.file?(path)
        data = File.binread(path)
        pos = 0
        size = data.bytesize
      end
      obj = ObjectFile.new("#{@name}(#{name})", data, pos, size)
      obj.archive = File.basename(@name)
      obj.from_path = path if @thin
      obj
    end
  end

  class Options
    attr_accessor :no_map_output, :relax, :compress_debug, :wrapper, :resolution, :pac_plt, :force_bti, :jobs, :merge, :out, :entry, :strip, :eh_hdr, :paths, :inputs, :undefined, :relro, :exec_stack, :trace, :static, :pie, :shared,
                  :interp, :no_interp, :export, :soname, :runpaths, :old_rpath, :symbolic, :symbolic_functions, :defs, :flags1, :gc, :print_gc, :build_id, :gnu_hash, :sysv_hash, :map, :defsyms, :wraps, :version_script, :required, :init_name, :fini_name, :traced, :retain_file, :retained, :auxiliaries, :filter, :audits, :depaudits, :spare_tags,
                  :package_metadata, :undefined_globs, :reverse, :shuffle, :unique, :nocopyreloc, :nonweak, :nonweak_functions, :dynamic_data,
                  :dynamic_lists, :list_binds, :excluded, :unresolved, :muldefs, :relocatable, :stack_size, :sysroot, :keep_boundaries,
                  :now, :textrel, :page, :image_base, :starts, :check_shlibs, :link_paths, :machine, :dependency_file, :option_files, :icf, :print_icf, :perf, :fix_843419, :fix_835769, :pack_relative,
                  :scripts, :entry_given, :check_sections
    attr_accessor :relax_gp, :elf32, :discard_all, :error_rwx, :spare_headers, :section_align, :start_stop_visibility

    def initialize
      @out = "a.out"
      @entry = "_start"
      @strip = 0
      @eh_hdr = false
      @paths = []
      @inputs = []
      @undefined = []
      @pack_relative = false
      @relro = true
      @relax = true
      @relax_gp = true
      @compress_debug = false
      @exec_stack = false
      @trace = false
      @static = false     # -static: no shared library may be linked
      @pie = false
      @shared = false
      @interp = nil       # (the machine's)
      @no_interp = false
      @export = false     # --export-dynamic
      @soname = nil
      @runpaths = []
      @old_rpath = false  # DT_RPATH for DT_RUNPATH
      @no_map_output = false # --no-mmap-output-file
      @symbolic = false
      @symbolic_functions = false
      @required = []      # --require-defined
      @init_name = "_init"
      @fini_name = "_fini"
      @traced = {}        # -y
      @retain_file = nil
      @retained = nil     # --retain-symbols-file: the names .symtab keeps
      @auxiliaries = []
      @filter = nil
      @audits = []
      @depaudits = []
      @spare_tags = 0
      @package_metadata = nil
      @undefined_globs = nil  # --undefined-glob
      @reverse = false        # --reverse-sections
      @shuffle = nil          # --shuffle-sections: the seed
      @unique = nil           # --unique
      @nocopyreloc = false
      @nonweak = false
      @nonweak_functions = false
      @dynamic_data = false
      @defs = false       # an undefined symbol of a shared library is an error
      @flags1 = 0         # further DT_FLAGS_1
      @gc = false         # --gc-sections
      @print_gc = false
      @merge = true
      @build_id = nil
      @gnu_hash = true
      @sysv_hash = false
      @map = nil          # -Map's file, "-" for the standard output
      @dependency_file = nil
      @icf = nil          # --icf: nil, :safe or :all
      @print_icf = false
      @option_files = []  # (version scripts and dynamic lists, for --dependency-file)
      @defsyms = []       # [name, expression, after a -T]
      @wraps = {}         # --wrap: the names
      @version_script = nil # a Names
      @dynamic_lists = nil  # a Names
      @list_binds = false # --dynamic-list: what it does not name is bound in a shared library as with -Bsymbolic
      @excluded = []      # --exclude-libs: archives' names, or ALL
      @unresolved = :error  # an undefined symbol of a program: :error, :warn or :ignore
      @muldefs = false
      @relocatable = false  # -r
      @stack_size = 0
      @sysroot = ""
      @keep_boundaries = true # -z nostart-stop-gc: a section whose __start_ is used stays
      @discard_all = false    # -x: no local symbols in .symtab
      @error_rwx = false      # --error-rwx-segments
      @spare_headers = 0      # --spare-program-headers: PT_NULL ones more
      @section_align = {}     # --section-align: an output section's least alignment
      @start_stop_visibility = 0 # -z start-stop-visibility=hidden: st_other of __start_ and __stop_
      @now = false        # -z now: a library's functions are found at the start, not at their first call
      @textrel = :warn    # an address in a read-only section that the dynamic linker has to write: :warn, true or false (-z text)
      @page = nil         # -z max-page-size (the machine's)
      @image_base = nil   # -Ttext-segment, --image-base
      @starts = {}        # --section-start, -Ttext, -Tdata, -Tbss: an output section's address
      @check_shlibs = true # what a shared library needs and nothing has is a program's error
      @link_paths = []    # -rpath-link: where the libraries that libraries need are
      @machine = nil      # -m, or the first file's
      @fix_843419 = false # (errata of Cortex-A53)
      @fix_835769 = false
      @pac_plt = false
      @wrapper = nil      # gcc's lto-wrapper, and the file with the names' resolutions that gcc asks for
      @resolution = nil
      @scripts = []       # -T
      @entry_given = false # (-e, which a script's ENTRY does not change)
      @check_sections = true
    end
  end

  # The words of an @file: separated by white space, with quotes and backslashes as gcc writes them
  def self.response_file(text)
    words = []
    word = nil
    quote = nil
    i = 0
    while i < text.size
      c = text[i]
      if c == "\\"
        i += 1
        word = (word || "") + text[i].to_s
      elsif !quote.nil?
        c == quote ? quote = nil : word += c
      elsif c == "'" || c == '"'
        quote = c
        word ||= ""
      elsif c == " " || c == "\t" || c == "\n" || c == "\r"
        words << word unless word.nil?
        word = nil
      else
        word = (word || "") + c
      end
      i += 1
    end
    words << word unless word.nil?
    words
  end

  # The command line, as gcc and clang write it for ld. inputs: [:file, path], [:lib, name], and
  # what changes how the next ones are read: [:whole, bool], [:as_needed, bool], [:static, bool], [:push, nil], [:pop, nil]
  def self.parse(argv)
    o = Options.new
    argv = argv.flat_map { |a| a.start_with?("@") ? response_file(File.read(a[1..])) : [a] }
    i = 0
    value = lambda do |a|
      i += 1
      raise Error, "#{a} needs a value" if i >= argv.size
      argv[i]
    end
    while i < argv.size
      a = argv[i]
      long = a.start_with?("--") ? a[1..] : a
      case long
      when "-o", "-output" then o.out = value.(a)
      when /\A-output=(.*)/ then o.out = $1
      when "-e", "-entry", /\A-entry=(.*)/
        o.entry = $1 || value.(a)
        o.entry_given = true
      when "-u", "-undefined" then o.undefined << value.(a)
      when /\A-undefined=(.*)/ then o.undefined << $1
      when "-L", "-library-path" then o.paths << value.(a)
      when /\A-L(.+)/, /\A-library-path=(.*)/ then o.paths << $1
      when "-l", "-library" then o.inputs << [:lib, value.(a)]
      when /\A-l(.+)/, /\A-library=(.*)/ then o.inputs << [:lib, $1]
      when "-whole-archive" then o.inputs << [:whole, true]
      when "-no-whole-archive" then o.inputs << [:whole, false]
      when "-s", "-strip-all" then o.strip = 2
      when "-S", "-strip-debug" then o.strip = 1 if o.strip == 0
      when "-relax" then o.relax = true
      when "-no-relax" then o.relax = false
      when "-relax-gp" then o.relax_gp = true
      when "-no-relax-gp" then o.relax_gp = false
      when "-eh-frame-hdr" then o.eh_hdr = true
      when "-no-eh-frame-hdr" then o.eh_hdr = false
      when "-t", "-trace" then o.trace = true
      when "-mmap-output-file" then o.no_map_output = false
      when "-no-mmap-output-file" then o.no_map_output = true
      when "-m", /\A-m(.+)/
        m = $1 || value.(a)
        m = "elf32lriscv" if m.start_with?("elf32lriscv_") # (_ilp32 and _ilp32f: the objects' flags say the float ABI)
        o.machine = { "elf_x86_64" => X86_64, "aarch64linux" => AARCH64, "elf64lriscv" => RISCV, "elf32lriscv" => RISCV }[m]
        o.elf32 = m == "elf32lriscv"
        raise Unsupported, "-m #{m}: only elf_x86_64, aarch64linux, elf64lriscv and elf32lriscv" if o.machine.nil?
      when "-EL" then nil
      when /\A-fix-cortex-a53-843419(=(adr|adrp|full))?\z/ then o.fix_843419 = true
      when "-no-fix-cortex-a53-843419" then o.fix_843419 = false
      when "-fix-cortex-a53-835769" then o.fix_835769 = true
      when "-no-fix-cortex-a53-835769" then o.fix_835769 = false
      when "-no-apply-dynamic-relocs" then nil
      when "-z"
        z = value.(a)
        case z
        when "relro" then o.relro = true
        when "norelro" then o.relro = false
        when "execstack" then o.exec_stack = true
        when "force-bti"
          raise Unsupported, "-z force-bti: only for AArch64" if o.machine == X86_64
          o.force_bti = true
        when "pac-plt"
          raise Unsupported, "-z pac-plt: only for AArch64" if o.machine == X86_64
          o.pac_plt = true
        when "defs" then o.defs = true
        when "undefs" then o.defs = false
        when "nodelete" then o.flags1 |= 8
        when "nodump" then o.flags1 |= 0x1000
        when "nocopyreloc" then o.nocopyreloc = true
        when "initfirst" then o.flags1 |= 0x20
        when "origin" then o.flags1 |= 0x80
        when "muldefs" then o.muldefs = true
        when "start-stop-gc" then o.keep_boundaries = false
        when "nostart-stop-gc" then o.keep_boundaries = true
        when /\Astack-size=(.+)/ then o.stack_size = Integer($1)
        when "global" then o.flags1 |= 2
        when "interpose" then o.flags1 |= 0x400
        when "nodlopen" then o.flags1 |= 0x40
        when "nodefaultlib" then o.flags1 |= 0x800
        when "now" then o.now = true
        when "lazy" then o.now = false
        when "text" then o.textrel = false
        when "notext", "textoff" then o.textrel = true
        when /\Amax-page-size=(.+)/ then o.page = page_size($1)
        when "copyreloc" then o.nocopyreloc = false
        when "combreloc", "nocombreloc", "keep-text-section-prefix", "nokeep-text-section-prefix", "ibt", "shstk",
             "unique-symbol",
             "nounique-symbol", "memory-seal", "nomemory-seal", "ibtplt", "noextern-protected-data", "extern-protected-data",
             "sectionheader", "nomark-plt", "call-nop=prefix-addr", "norewrite-endbr"
          nil
        when "noexecstack", "separate-code", "noseparate-code" then nil
        # (both as nfld does it: an input's .note.GNU-stack may ask for an executable stack, and each PT_LOAD has its own pages)
        when "execstack-if-needed", "separate-loadable-segments" then nil
        when "start-stop-visibility=hidden" then o.start_stop_visibility = 2
        when "pack-relative-relocs" then o.pack_relative = true
        when "nopack-relative-relocs" then o.pack_relative = false
        when /\Acommon-page-size=/, /\A(cet|lam-u48|lam-u57|lam)-report=/, /\Alam-u(48|57)\z/, /\Ax86-64-(baseline|v[234])\z/ then nil
        else raise Unsupported, "-z #{z}: not supported"
        end
      when "-plugin" then value.(a)
      when "-rpath-link" then o.link_paths.concat(value.(a).split(":"))
      when /\A-rpath-link=(.*)/ then o.link_paths.concat($1.split(":"))
      when "-allow-shlib-undefined" then o.check_shlibs = false
      when "-no-allow-shlib-undefined" then o.check_shlibs = true
      when /\A-Ttext-segment(=(.+))?\z/, /\A-image-base(=(.+))?\z/ then o.image_base = address_of(a, $2 || value.(a))
      when /\A-T(text|data|bss)(=(.+))?\z/
        name = ".#{$1}"
        o.starts[name] = address_of(a, $3 || value.(a), 16)
      when /\A-section-start(=(.+))?\z/
        name, at = ($2 || value.(a)).split("=", 2)
        o.starts[name] = address_of(a, at.to_s, 16)
      when "-dynamic-linker", "-I" then o.interp = value.(a)
      when /\A-dynamic-linker=(.*)/ then o.interp = $1
      when "-no-dynamic-linker" then o.no_interp = true
      when "-static"
        o.static = true
        o.inputs << [:static, true]
      when "-Bstatic", "-dn", "-non_shared" then o.inputs << [:static, true]
      when "-Bdynamic", "-dy", "-call_shared" then o.inputs << [:static, false]
      when "-as-needed" then o.inputs << [:as_needed, true]
      when "-no-as-needed" then o.inputs << [:as_needed, false]
      when "-push-state" then o.inputs << [:push, nil]
      when "-pop-state" then o.inputs << [:pop, nil]
      when "-pie", "-pic-executable" then o.pie = true
      when "-static-pie"
        o.pie = true
        o.static = true
        o.no_interp = true
        o.inputs << [:static, true]
      when "-no-pie" then o.pie = false
      when "-shared", "-Bshareable" then o.shared = true
      when "-soname", "-h" then o.soname = value.(a)
      when /\A-soname=(.*)/ then o.soname = $1
      when "-rpath", "-R" then o.runpaths.concat(value.(a).split(":"))
      when /\A-rpath=(.*)/ then o.runpaths.concat($1.split(":"))
      when "-enable-new-dtags" then o.old_rpath = false
      when "-disable-new-dtags" then o.old_rpath = true
      when "-E", "-export-dynamic" then o.export = true
      when "-no-export-dynamic" then o.export = false
      when "-Bsymbolic" then o.symbolic = true
      when "-Bsymbolic-functions" then o.symbolic_functions = true
      when "-Bsymbolic-non-weak" then o.nonweak = true
      when "-Bsymbolic-non-weak-functions" then o.nonweak_functions = true
      when "-Bno-symbolic" then o.symbolic = o.symbolic_functions = o.nonweak = o.nonweak_functions = false
      when "-dynamic-list-data" then o.dynamic_data = true
      when /\A-require-defined(=(.*))?\z/
        name = $2 || value.(a)
        o.required << name
        o.undefined << name
      when /\A-init(=(.*))?\z/ then o.init_name = $2 || value.(a)
      when /\A-fini(=(.*))?\z/ then o.fini_name = $2 || value.(a)
      when "-y", /\A-trace-symbol(=(.*))?\z/ then o.traced[$2 || value.(a)] = true
      when /\A-y(.+)/ then o.traced[$1] = true
      when /\A-retain-symbols-file(=(.*))?\z/ then o.retain_file = o.option_files.push($2 || value.(a)).last
      when "-f", "-auxiliary" then o.auxiliaries << value.(a)
      when /\A-auxiliary=(.*)/ then o.auxiliaries << $1
      when "-F", "-filter" then o.filter = value.(a)
      when /\A-filter=(.*)/ then o.filter = $1
      when /\A-audit(=(.*))?\z/ then o.audits << ($2 || value.(a))
      when "-P", "-depaudit" then o.depaudits << value.(a)
      when /\A-depaudit=(.*)/ then o.depaudits << $1
      when /\A-spare-dynamic-tags(=(.*))?\z/ then o.spare_tags = Integer($2 || value.(a))
      when /\A-package-metadata(=(.*))?\z/
        text = $2.to_s.gsub(/%[0-9a-fA-F]{2}/) { |e| e[1..].to_i(16).chr }
        o.package_metadata = text.empty? ? nil : text
      when "-no-undefined" then o.defs = true
      when "-start-group", "-end-group", "-(", "-)", "-X", "-discard-locals",
           "-no-copy-dt-needed-entries", "-nostdlib", "-sort-common", "-warn-common", "-fatal-warnings", "-no-fatal-warnings",
           "-no-keep-memory", "-cref", "-no-print-gc-sections", "-no-warn-rwx-segments", "-no-warn-execstack",
           "-warn-execstack", "-warn-rwx-segments", "-no-warn-mismatch", "-no-ld-generated-unwind-info", "-ld-generated-unwind-info",
           "-undefined-version", "-no-undefined-version", "-no-rosegment", "-rosegment",
           "-no-warn-symbol-ordering", "-no-call-graph-profile-sort", "-no-demangle", "-demangle", "-Qy", "-no-allow-multiple-definition",
           "-no-fork", "-fork", "-traditional-format",
           "-error-limit=0",
           # (nfld keeps each function's address its own unless --icf)
           "-ignore-data-address-equality"
        nil
      when "-gdb-index" then o.gdb_index = true
      when "-no-gdb-index" then o.gdb_index = false
      when "-x", "-discard-all" then o.discard_all = true
      when "-noinhibit-exec" then o.unresolved = :warn if o.unresolved == :error
      when "-error-rwx-segments" then o.error_rwx = true
      when /\A-spare-program-headers(=(.*))?\z/ then o.spare_headers = Integer($2 || value.(a))
      when /\A-section-align(=(.*))?\z/
        name, align = ($2 || value.(a)).split("=", 2)
        n = address_of(a, align.to_s)
        raise Error, "#{a}: #{align} is no power of two" if n == 0 || n & (n - 1) != 0
        o.section_align[name] = n
      when "-hash-style" then hash_style(o, value.(a))
      when /\A-hash-style=(.*)/ then hash_style(o, $1)
      when "-build-id" then o.build_id = "plain"
      when /\A-build-id=(.*)/ then o.build_id = $1 == "none" ? nil : $1
      when "-no-build-id" then o.build_id = nil
      when "-gc-sections" then o.gc = true
      when "-no-gc-sections" then o.gc = false
      when "-print-gc-sections" then o.print_gc = true
      when /\A-pack-dyn-relocs=(relr|none)\z/ then o.pack_relative = $1 == "relr" # (lld's and mold's -z pack-relative-relocs)
      when "-dependency-file" then o.dependency_file = value.(a)
      when /\A-dependency-file=(.*)/ then o.dependency_file = $1
      when "-Map" then o.map = value.(a)
      when /\A-Map=(.*)/ then o.map = $1
      when "-M", "-print-map" then o.map = "-"
      when "-defsym" then o.defsyms << (defsym(value.(a)) << !o.scripts.empty?)
      when /\A-defsym=(.*)/ then o.defsyms << (defsym($1) << !o.scripts.empty?)
      when "-wrap" then o.wraps[value.(a)] = true
      when /\A-wrap=(.*)/ then o.wraps[$1] = true
      when "-version-script" then o.version_script = names_file(o.option_files.push(value.(a)).last, o.version_script)
      when /\A-version-script=(.*)/ then o.version_script = names_file(o.option_files.push($1).last, o.version_script)
      when "-dynamic-list", /\A-dynamic-list=(.*)/
        o.dynamic_lists = names_file(o.option_files.push($1 || value.(a)).last, o.dynamic_lists)
        o.list_binds = true
      when /\A-export-dynamic-symbol-list=(.*)/ then o.dynamic_lists = names_file(o.option_files.push($1).last, o.dynamic_lists)
      when "-export-dynamic-symbol" then (o.dynamic_lists ||= Names.new).add(value.(a), nil)
      when /\A-export-dynamic-symbol=(.*)/ then (o.dynamic_lists ||= Names.new).add($1, nil)
      when "-exclude-libs" then o.excluded.concat(value.(a).split(/[,:]/))
      when /\A-exclude-libs=(.*)/ then o.excluded.concat($1.split(/[,:]/))
      when "-allow-multiple-definition" then o.muldefs = true
      when "-warn-unresolved-symbols" then o.unresolved = :warn
      when "-error-unresolved-symbols" then o.unresolved = :error
      when "-unresolved-symbols=ignore-all", "-unresolved-symbols=ignore-in-object-files" then o.unresolved = :ignore
      when "-unresolved-symbols=report-all", "-unresolved-symbols=ignore-in-shared-libs" then o.unresolved = :error
      when "-sysroot" then o.sysroot = value.(a)
      when /\A-sysroot=(.*)/ then o.sysroot = $1
      when /\A-O(\d?)\z/ then o.merge = $1 != "0"
      when "-threads", "-no-threads" then o.jobs = a == "-threads" ? nil : 1
      when /\A-threads=(\d+)\z/, /\A-thread-count=(\d+)\z/ then o.jobs = $1.to_i
      when "-thread-count" then o.jobs = value.(a).to_i
      when /\A-plugin-opt=(.*)/
        text = $1
        if text.start_with?("-fresolution=") then o.resolution = text[13..]
        elsif File.basename(text) == "lto-wrapper" then o.wrapper = text
        end
      when /\A-flto(=.*)?\z/ then nil
      when /\A-icf=(none|safe|all)\z/ then o.icf = $1 == "none" ? nil : $1.to_sym
      when "-print-icf-sections" then o.print_icf = true
      when "-no-print-icf-sections" then o.print_icf = false
      when /\A-color-diagnostics/, /\A-sort-section=/ then nil
      # (they ask for nothing that nfld does otherwise: warnings about other things, statistics, how the process ends)
      when "-w", "-no-warnings", "-warn-once", "-no-warn-common", "-warn-textrel", "-warn-shared-textrel", "-sort-section",
           "-dc", "-dp", "-no-color-diagnostics", "-stats", "-quick-exit", "-no-quick-exit", "-detach", "-no-detach",
           "-no-fat-lto-objects", "-apply-dynamic-relocs", "-discard-none", "-no-error-rwx-segments"
        nil
      when "-perf" then o.perf = true
      when "-no-icf" then o.icf = nil
      when "-start-lib" then o.inputs << [:lazy, true]
      when "-end-lib" then o.inputs << [:lazy, false]
      when /\A-undefined-glob(=(.*))?\z/ then (o.undefined_globs ||= Names.new).add($2 || value.(a), nil)
      when /\A-unique(=(.*))?\z/ then (o.unique ||= Names.new).add($2 || value.(a), nil)
      when "-reverse-sections" then o.reverse = true
      when /\A-shuffle-sections(=(.*))?\z/ then o.shuffle = $2.nil? ? rand(0x40000000) : Integer($2)
      when /\A-separate-debug-file(=(.*))?\z/ then o.debug_file = $2.to_s
      when "-no-separate-debug-file" then o.debug_file = nil
      # (zstd is not written: the sections stay as they are)
      when "-compress-debug-sections" then o.compress_debug = compression(value.(a))
      when /\A-compress-debug-sections=(.*)/ then o.compress_debug = compression($1)
      when "-r", "-relocatable", "-i" then o.relocatable = true
      when "-check-sections" then o.check_sections = true
      when "-no-check-sections" then o.check_sections = false
      when /\A-T(rodata|ldata)-segment/ then raise Unsupported, "#{a}: not supported yet"
      when "-T", "-script", /\A-script=(.*)/, /\A-T(.+)/
        o.scripts << ($1 || value.(a))
        o.inputs << [:script, o.scripts.last]
      when "-q", "-emit-relocs" then o.emit_relocs = true
      when "-N", "-omagic" then o.magic = :N
      when "-n", "-nmagic" then o.magic ||= :n
      when "-no-omagic", "-no-nmagic" then o.magic = nil
      when "-oformat" then o.binary = binary_format?(value.(a))
      when /\A-oformat=(.*)/ then o.binary = binary_format?($1)
      when /\A-./ then raise Unsupported, "unknown option #{a}"
      else o.inputs << [:file, a]
      end
      i += 1
    end
    if o.relocatable
      raise Error, "-r with -shared" if o.shared
      raise Unsupported, "-r with -T: not supported" unless o.scripts.empty?
      raise Unsupported, "-r with --section-align: not supported" unless o.section_align.empty?
      raise Unsupported, "-r with --gc-sections: not supported" if o.gc
      raise Unsupported, "-r with -Map: not supported" unless o.map.nil?
      o.static = true
      o.pie = false
      o.inputs.unshift([:static, true])
      o.inputs.reject! { |kind, what| kind == :static && !what }
    end
    o.pie = false if o.shared
    raise Unsupported, "--section-align with -T: not supported (the script aligns)" unless o.section_align.empty? || o.scripts.empty?
    raise Unsupported, "--spare-program-headers with -T: not supported" unless o.spare_headers == 0 || o.scripts.empty?
    check_emit(o)
    o
  end

  # How many processors this process may use (Linux's list, such as 0-3,8)
  def self.processors
    list = File.read("/proc/self/status")[/^Cpus_allowed_list:\s*(\S+)/, 1]
    count = list.to_s.split(",").sum { |range| (range.split("-").last.to_i - range.to_i) + 1 }
    count.clamp(1, 16)
  rescue SystemCallError
    1
  end

  # --compress-debug-sections' format: :zlib, :zstd or false
  def self.compression(format)
    return :zlib if format == "zlib" || format == "zlib-gabi"
    format == "zstd" ? :zstd : false
  end

  def self.hash_style(o, style)
    raise Unsupported, "--hash-style=#{style}: gnu, sysv, both or none" unless %w[gnu sysv both none].include?(style)
    o.gnu_hash = style == "gnu" || style == "both"
    o.sysv_hash = style == "sysv" || style == "both"
  end

  def self.page_size(text)
    size = text.match?(/\A(0[xX]\h+|\d+)\z/) ? Integer(text) : 0
    raise Unsupported, "-z max-page-size=#{text}: not supported" if size < PAGE || size & size - 1 != 0 || size > 1 << 30
    size
  end

  # -Ttext's addresses are hexadecimal without 0x too
  def self.address_of(option, text, base = 0)
    raise Error, "#{option}: #{text} is no address" unless text.match?(base == 16 ? /\A(0[xX])?\h+\z/ : /\A(0[xX]\h+|\d+)\z/)
    base == 16 ? text.hex : Integer(text)
  end

  # NAME=EXPRESSION, the latter a number or a symbol with a number added
  def self.defsym(text)
    name, value = text.split("=", 2)
    raise Error, "--defsym #{text}: not NAME=VALUE" if value.nil? || name.empty?
    [name.strip, value.strip]
  end

  def self.names_file(path, names)
    raise Error, "cannot open #{path}" unless File.file?(path)
    names ||= Names.new
    names.read(path, File.read(path))
    names
  end

  # The names of a version script or a dynamic list, each with its version: nil (a list's, or a script's with no version names),
  # a version's name, or :local.
  class Names
    attr_reader :versions

    # (the names that are no patterns)
    def each_exact = @exact.each_key { |name| yield name }

    def initialize
      @exact = {}
      @globs = []     # [pattern, version]; a name takes the last one that it matches,
      @rest = nil     # and `*` after all others
      @has_rest = false
      @versions = []  # [name, the versions it follows]
    end

    def read(path, text)
      words = text.gsub(%r{/\*.*?\*/}m, " ").gsub(/#[^\n]*/, " ").scan(/"[^"]*"|[{};]|[^\s{};"]+/)
      i = 0
      while i < words.size
        version = nil
        if words[i] != "{"
          version = words[i]
          i += 1
        end
        raise Error, "#{path}: a { is missing before #{words[i].inspect}" if words[i] != "{"
        i += 1
        local = false
        language = false
        until words[i] == "}" && !language
          w = words[i]
          case w
          when nil then raise Error, "#{path}: a } is missing"
          when ";" then nil
          when "}" then language = false
          when "extern"
            raise Unsupported, "#{path}: extern #{words[i + 1]} is not supported: the names as they are mangled" if words[i + 1] != "\"C\""
            raise Error, "#{path}: a { is missing after extern" if words[i + 2] != "{"
            language = true
            i += 2
          when "global:", "local:" then local = w == "local:"
          else
            if (w == "global" || w == "local") && words[i + 1] == ":"
              local = w == "local"
              i += 1
            elsif w.start_with?("global:", "local:") # (local:*)
              local = w.start_with?("local:")
              add(w[(local ? 6 : 7)..], local ? :local : version)
            else
              w = w[1..-2] if w.start_with?("\"")
              add(w, local ? :local : version)
            end
          end
          i += 1
        end
        i += 1
        after = []
        while i < words.size && words[i] != ";"
          after << words[i]
          i += 1
        end
        i += 1
        @versions << [version, after] unless version.nil?
      end
    end

    def add(pattern, version)
      if pattern == "*"
        @rest = version
        @has_rest = true
      elsif pattern.match?(/[*?\[]/)
        @globs << [glob(pattern), version]
      else
        @exact[pattern] = version
      end
    end

    def glob(pattern)
      text = "\\A"
      i = 0
      while i < pattern.size
        c = pattern[i]
        stop = c == "[" ? pattern.index("]", i + 1) : nil
        if !stop.nil?
          text += "[" + pattern[i + 1...stop].sub(/\A!/, "^") + "]"
          i = stop
        else
          text += c == "*" ? ".*" : c == "?" ? "." : Regexp.escape(c)
        end
        i += 1
      end
      Regexp.new(text + "\\z")
    end

    def match?(name) = @exact.key?(name) || @has_rest || @globs.any? { |re, _| re.match?(name) }

    # The version of a name that matches
    def version(name)
      return @exact[name] if @exact.key?(name)
      i = @globs.size - 1
      while i >= 0
        return @globs[i][1] if @globs[i][0].match?(name)
        i -= 1
      end
      @rest
    end
  end

  # zlib's format (RFC 1950, RFC 1951), for compressed debug sections: mrbbc's runtime has no Zlib.
  class Inflate
    ORDER = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15].freeze
    LENGTHS = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258].freeze
    LENGTH_BITS = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0].freeze
    DISTANCES = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                 8193, 12289, 16385, 24577].freeze

    def initialize(data, from, to, size)
      @data = data
      @at = from + 2 # (the header)
      @to = to
      @bits = 0
      @count = 0
      @size = size
      @out = "\0".b * size
      @pos = 0
      @bad = false
    end

    # The text, or nil when the data is damaged
    def run
      return nil if @data.getbyte(@at - 2) & 15 != 8 || (@data.getbyte(@at - 2) * 256 + @data.getbyte(@at - 1)) % 31 != 0
      last = false
      until last || @bad
        last = bits(1) == 1
        case bits(2)
        when 0 then stored
        when 1
          lengths = Array.new(144, 8) + Array.new(112, 9) + Array.new(24, 7) + Array.new(8, 8)
          block(codes(lengths), codes(Array.new(30, 5)))
        when 2 then dynamic
        else @bad = true
        end
      end
      @bad || @pos != @size || !checked? ? nil : @out
    end

    # The Adler-32 after the data
    def checked?
      @at -= @count / 8 # (whole bytes that were taken and not used)
      a = 1
      b = 0
      i = 0
      while i < @size
        stop = i + 3000
        stop = @size if stop > @size
        while i < stop
          a += @out.getbyte(i)
          b += a
          i += 1
        end
        a %= 65521
        b %= 65521
      end
      @at + 4 <= @to && @data.byteslice(@at, 4).unpack1("N") == b * 65536 + a
    end

    def bits(n)
      while @count < n
        if @at >= @to
          @bad = true
          return 0
        end
        @bits |= @data.getbyte(@at) << @count
        @at += 1
        @count += 8
      end
      v = @bits & (1 << n) - 1
      @bits >>= n
      @count -= n
      v
    end

    def stored
      @at -= @count / 8
      @bits = 0
      @count = 0
      n = @at + 4 <= @to ? @data.getbyte(@at) | @data.getbyte(@at + 1) << 8 : -1
      @at += 4
      if n < 0 || @at + n > @to || @pos + n > @size
        @bad = true
        return
      end
      @out[@pos, n] = @data.byteslice(@at, n) if n > 0
      @at += n
      @pos += n
    end

    # A table by the next 9 bits: symbol << 4 | length; and for the longer codes, one of each length's first code, its count and
    # the symbols in order
    def codes(lengths)
      counts = Array.new(16, 0)
      lengths.each { |n| counts[n] += 1 }
      counts[0] = 0
      starts = Array.new(17, 0)
      firsts = Array.new(17, 0)
      n = 1
      while n <= 15
        starts[n + 1] = starts[n] + counts[n]
        firsts[n + 1] = (firsts[n] + counts[n]) << 1
        n += 1
      end
      symbols = Array.new(lengths.size, 0)
      quick = Array.new(512, 0)
      places = starts.dup
      lengths.each_with_index do |len, sym|
        next if len == 0
        symbols[places[len]] = sym
        if len <= 9
          code = firsts[len] + places[len] - starts[len]
          turned = 0
          len.times { |i| turned |= 1 << len - 1 - i if code >> i & 1 == 1 }
          while turned < 512
            quick[turned] = sym << 4 | len
            turned += 1 << len
          end
        end
        places[len] += 1
      end
      [quick, counts, starts, firsts, symbols]
    end

    def symbol(table)
      while @count < 15 && @at < @to
        @bits |= @data.getbyte(@at) << @count
        @at += 1
        @count += 8
      end
      e = table[0][@bits & 511]
      n = e & 15
      sym = e >> 4
      if n == 0
        code = 0
        loop do
          code = code << 1 | (@bits >> n & 1)
          n += 1
          break if code - table[3][n] < table[1][n]
          if n == 15
            @bad = true
            return 256
          end
        end
        sym = table[4][table[2][n] + code - table[3][n]]
      end
      if n > @count
        @bad = true
        return 256
      end
      @bits >>= n
      @count -= n
      sym
    end

    def dynamic
      literals = bits(5) + 257
      distances = bits(5) + 1
      n = bits(4) + 4
      lengths = Array.new(19, 0)
      n.times { |i| lengths[ORDER[i]] = bits(3) }
      table = codes(lengths)
      lengths = []
      while lengths.size < literals + distances && !@bad
        sym = symbol(table)
        if sym < 16 then lengths << sym
        else
          again = sym == 16 ? lengths.last || 0 : 0
          count = sym == 16 ? 3 + bits(2) : sym == 17 ? 3 + bits(3) : 11 + bits(7)
          count.times { lengths << again }
        end
      end
      return if @bad
      block(codes(lengths.first(literals)), codes(lengths.drop(literals)))
    end

    def block(literals, distances)
      out = @out
      loop do
        sym = symbol(literals)
        if sym < 256
          return @bad = true if @pos >= @size
          out.setbyte(@pos, sym)
          @pos += 1
        elsif sym == 256
          return
        else
          sym -= 257
          return @bad = true if sym > 28
          n = LENGTHS[sym] + bits(LENGTH_BITS[sym])
          d = symbol(distances)
          return @bad = true if @bad || d > 29
          back = DISTANCES[d] + bits(d < 4 ? 0 : d / 2 - 1)
          return @bad = true if back > @pos || @pos + n > @size
          i = @pos
          @pos += n
          while i < @pos
            out.setbyte(i, out.getbyte(i - back))
            i += 1
          end
        end
      end
    end
  end

  # The output section of an input section's name: .text.foo is .text's. Names that are C identifiers keep their own, for the
  # __start_ and __stop_ symbols.
  PREFIXES = %w[.data.rel.ro .text .rodata .data .bss .tdata .tbss .init_array .fini_array .preinit_array .gcc_except_table
                .ldata .lrodata .lbss .sdata .sbss .srodata].freeze
  def self.out_name(name)
    return name unless name.start_with?(".")
    if name.start_with?(".gnu.linkonce.")
      kind = name.split(".")[3]
      return { "t" => ".text", "r" => ".rodata", "d" => ".data", "b" => ".bss", "td" => ".tdata", "tb" => ".tbss" }[kind] || name
    end
    PREFIXES.each { |p| return p if name == p || (name.start_with?(p) && name.getbyte(p.bytesize) == 46) }
    name
  end

  class Linker
    attr_reader :rv32

    def initialize(options)
      @o = options
      @riscv = false
      @rv32 = false
      @elf_flags = 0
      @riscv_paired = nil
      @objects = []
      @read_files = {} # (for --dependency-file)
      @globals = {}
      @groups = {}
      @loads = []      # the archive members to read: [archive, place, the name that asks for it]
      @errors = []
      @got = []        # [symbol, what], a word each: :addr, :tpoff, :jump, :resolver (an IFUNC's answer),
                       # :module and :dtpoff (TLSGD), :zero
      @plt = []        # by PLT entry: its symbol and GOT slot
      @outs = []
      @by_name = {}
      @tls_start = 0
      @tls_end = 0
      @got_section = nil
      @plt_section = nil
      @copies = nil    # the section of the shared libraries' data that the program has a copy of
      @libraries = []
      @met = NfldCodec.names_new         # the compiled linker's table of the global symbols' names (add_object),
      @met_symbols = []                  # their symbols by their numbers there,
      @group_names = NfldCodec.names_new # and its table of the COMDAT groups' names, in place of @groups
      @added = []      # every shared library that was read, in their order: a name is looked up in them (exporter),
      @found = -1      # and the symbol that the last look found
      @added_data = []
      @added_places = "".b
      @wanted = {}     # the names that a shared library uses: the program's own definition is given to it
                       # (wanted?: with those that one defines)
      @rels = []       # the dynamic linker's relocations: [section, offset, type, symbol, addend]
      @imports = []
      @exported = []
      @module_got = -1 # (the two slots of TLSLD)
      @static_tls = false
      @shared = options.shared
      @pic = options.shared || options.pie
      @machine = options.machine
      dynamic_types
      @page = options.page || machine_page
      @base = options.image_base || (@pic ? 0 : Nfld.align(BASE, @page))
      raise Unsupported, "an image base that is not a multiple of the page's size" if @base % @page != 0
      @lazies = []       # the functions found at their first call: their PLT entries, by .got.plt slot and .rela.plt relocation
      @gotplt_section = nil
      @jump_section = nil
      @textrel = false
      @dynamic = @pic
      @rela_section = nil
      @hdr_section = nil
      @property = nil
      @patches = {}
      @eh_sections = []
      @warned = {}
      @missed = {}
      @named = nil
      @build_id = nil
      @build_id_sums = false
      @mapped = nil # (the output file, while a compiled linker writes it: map_output)
      @file_size = 0
      @laps = @o.perf ? [] : nil
      @lap_from = 0.0
      @trees = []        # the objects of link-time optimization, in the first link
      @translated = nil
      @placed = false
      @asked = []
    end

    # What differs between the machines: the numbers of the relocations that the dynamic linker applies,
    def dynamic_types
      @r_word = 1       # an address of a symbol
      @r_copy = 5
      @r_glob = 6       # (the same in a GOT slot)
      @r_jump = 7
      @r_relative = 8
      @r_module = 16
      @r_dtpoff = 17
      @r_tpoff = 18
      @r_desc = 36
      @r_irelative = 37
    end

    # the page size to be ready for, the dynamic linker,
    def machine_page = PAGE

    def machine_interp = "/lib64/ld-linux-x86-64.so.2"

    # where libraries are, and the size of the PLT's first entry.
    def machine_dirs = %w[/lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu]

    def plt_head_size = 16

    def plt_entry_size = 16

    # (.note.gnu.property's bytes: AArch64's)
    def property_note = nil

    # Where the thread pointer is in the addresses of the program's thread-local variables, and what _TLS_MODULE_BASE_ is (what a
    # TLSDESC sequence for the file's own variables starts from: their DTPOFF32 is from the thread pointer in a program)
    def thread_pointer = @riscv ? @tls_start : @tls_end

    def tls_module_base = @shared ? @tls_start : @tls_end

    def link
      lap(nil)
      read_all
      lap("read")
      return optimize unless @trees.empty?
      make_common
      assign_defsyms
      check
      other = @libraries.find { |f| (f.machine == 243) != @riscv }
      raise Error, "#{other.name}: a shared library for another machine" unless other.nil?
      name_versions
      lap("names")
      collect_garbage if @o.gc
      lap("gc")
      fold_identical unless @o.icf.nil? || !@o.scripts.empty? # (a linker script says where each section goes)
      lap("icf")
      assign
      lap("assign")
      merge_strings if @o.merge
      lap("merge")
      scan
      lap("scan")
      synthesize
      lap("synthesize")
      layout
      place_islands
      lap("layout")
      if @riscv
        riscv_relax
        layout # (with the code's new sizes)
        lap("relax")
      end
      define_linker_symbols
      check
      write
      lap("write")
      write_map unless @o.map.nil?
      write_dependencies unless @o.dependency_file.nil?
      lap("rest")
      print_laps
    end

    # --perf: the time of each stage of the link, on stderr (name: where the time since the last call went; nil starts)
    def lap(name)
      return if @laps.nil?
      now = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      @laps << [name, now - @lap_from] unless name.nil?
      @lap_from = now
    end

    def print_laps
      return if @laps.nil?
      total = 0.0
      @laps.each { |_, t| total += t }
      @laps.each { |name, t| $stderr.puts format("nfld: %-10s %7.1f ms", name, t * 1000) }
      $stderr.puts format("nfld: %-10s %7.1f ms", "all", total * 1000)
    end

    # --dependency-file: a rule of make for the output with every file that was read, and an empty one for each, so that
    # make goes on when one is gone (as GNU ld writes it)
    def write_dependencies
      files = (@read_files.keys + @o.option_files).uniq
      text = "#{@o.out}:".dup
      files.each { |f| text << " \\\n  " << f }
      text << "\n"
      files.each { |f| text << "\n" << f << ":\n" }
      File.binwrite(@o.dependency_file, text)
    end

    # (code of the linker's own between the inputs': AArch64's)
    def place_islands = nil

    def read_all
      @o.retained = File.read(@o.retain_file).split.to_h { |n| [n, true] } unless @o.retain_file.nil?
      @o.undefined.each { |n| reference(global(n), false) }
      reference(global(@o.entry), false) unless @shared || @o.relocatable
      @o.defsyms.each do |name, value|
        s = global(name)
        s.kind = STRONG
        s.assigned = true
        s.file = nil
        s.version = nil
        value.scan(DEFSYM_NAME) { |n| reference(global(n), false) }
      end
      read_inputs
      read_asked
      settle_libraries
      check
    end

    def error(text)
      @errors << text
      check if @errors.size >= 20
    end

    def check
      raise Error, @errors.uniq.join("\nnfld: ") unless @errors.empty?
    end

    # ---- the inputs

    def global(name)
      s = @globals[name]
      return s unless s.nil?
      s = Symbol_.new(name)
      @globals[name] = s
      file = @added.empty? ? nil : exporter(name)
      take_shared(s, file, @found) unless file.nil?
      s
    end

    # The shared library that has a name for a file that asks for it, with the symbol in @found: the first library that
    # defines it, by its default definition, or by another when the name is one with its version (name@version).
    def exporter(name)
      return definer(name) unless name.include?("@")
      k = 0
      while k < @added.size
        file = @added[k]
        i = file.find(name)
        i = file.find_hidden(name) if i < 0
        if i >= 0
          @found = i
          return file
        end
        k += 1
      end
      nil
    end

    # The first shared library with a default definition of the name, and the symbol in @found. One call looks in the
    # tables of all the libraries (@added_data and @added_places are theirs); it stops at a library that has none (-2 - k
    # for library k), which is asked by itself.
    def definer(name)
      return nil if name.bytesize <= LINKER_SYMBOL_BYTES && LINKER_SYMBOLS.key?(name)
      k = 0
      while k < @added.size
        found = NfldCodec.dso_find(@added_data, @added_places, k, name)
        return nil if found == -1
        if found >= 0
          @found = found & 0xffffffff
          return @added[found >> 32]
        end
        k = -2 - found
        i = @added[k].find_listed(name)
        if i >= 0
          @found = i
          return @added[k]
        end
        k += 1
      end
      nil
    end

    def take_shared(s, file, i)
      s.kind = SHARED
      s.file = file
      s.version = file.version(i)
      s.value = file.value(i)
      s.size = file.size(i)
      s.type = file.type(i)
      s.other = 0
      s.pcs = file.pcs(i)
    end

    def read_inputs
      whole = false
      @static = false
      @as_needed = false
      saved = []
      @alone = @o.relocatable || (@o.jobs || Nfld.processors) < 2 # (no other process writes the output)
      @o.inputs.each do |kind, what|
        case kind
        when :whole then whole = what
        when :lazy then @lazy = what
        when :static then @static = what
        when :as_needed then @as_needed = what
        when :push then saved << [whole, @static, @as_needed]
        when :pop
          raise Error, "--pop-state without --push-state" if saved.empty?
          whole, @static, @as_needed = saved.pop
        when :lib then read_file(find_library(what), whole)
        when :script then read_script_files(what)
        else read_file(what, whole)
        end
      end
    end

    def find_library(name)
      exact = name.start_with?(":")
      files = exact ? [name[1..]] : @static ? ["lib#{name}.a"] : ["lib#{name}.so", "lib#{name}.a"]
      @o.paths.each do |d|
        d = @o.sysroot + d.sub(/\A(=|\$SYSROOT)/, "") if d.start_with?("=", "$SYSROOT")
        files.each do |f|
          path = File.join(d, f)
          return path if File.file?(path)
        end
      end
      raise Error, "cannot find -l#{name} (#{files.join(" or ")} in the -L directories)"
    end

    def read_file(path, whole)
      raise Error, "cannot open #{path}" unless File.file?(path)
      @read_files[path] = true
      data = File.binread(path)
      if data.start_with?("!<arch>\n") || data.start_with?("!<thin>\n")
        add_archive(Archive.new(path, data), whole)
      elsif data.start_with?("\x7fELF".b)
        if data.byteslice(16, 2) == "\x03\0".b
          raise Error, "#{path}: a shared library in a #{@o.relocatable ? "-r" : "-static"} link" if @o.static
          file = SharedFile.new(path, data)
          check_machine(file)
          add_library(file)
        elsif @lazy && !whole
          add_archive(LazyObject.new(path, data), false)
        else
          # (the compiled linker's large inputs are mapped, and their pages come when they are read: the processes that
          # write the output ask for their own, so only a link that writes by itself asks for an object's here)
          NfldCodec.read_ahead(data) if @alone
          add_object(ObjectFile.new(path, data, 0, data.bytesize))
        end
      else
        read_script(path, data, whole)
      end
      drain
    end

    # (a mix of x86-64 and riscv64 is an error of its own: take_machine)
    def check_machine(file)
      return if file.machine == @machine || (@machine != AARCH64 && (file.machine == X86_64 || file.machine == RISCV))
      raise Unsupported, "#{file.name}: not a file for little-endian #{MACHINES[@machine]}"
    end

    # Whether a shared library uses the name or has a default definition of it
    def wanted?(name) = @wanted.key?(name) || !definer(name).nil?

    # The library's names: those that are undefined so far are now its, the others are looked up in it when a file asks
    # (global).
    def add_library(file)
      same = @libraries.find { |f| f.soname == file.soname }
      unless same.nil?
        same.as_needed = false unless @as_needed
        return
      end
      file.as_needed = @as_needed
      puts file.name if @o.trace
      @libraries << file
      file.names.each { |name| puts "#{file.name}: symbol #{name}" if !name.nil? && @o.traced.key?(name) } unless @o.traced.empty?
      @globals.each_value do |s|
        next unless s.kind < SHARED
        i = file.find(s.name)
        i = file.find_hidden(s.name) if i < 0 && s.name.include?("@")
        take_shared(s, file, i) if i >= 0
      end
      @added << file
      @added_data << file.data
      @added_places << file.place
      file.undefined.each do |name|
        @wanted[name] = true
        s = global(name)
        s.wanted = true
        @loads << [s.archive, s.member, s] if s.kind == LAZY
      end
    end

    # Which libraries the output needs: with --as-needed, those that define something an object uses
    def settle_libraries
      @globals.each_value { |s| s.file.used = true if s.kind == SHARED && !s.weak_ref }
      all = @libraries.dup
      @libraries.select! { |f| f.used || !f.as_needed }
      check_libraries(all) if @o.check_shlibs && !@shared && @o.unresolved == :error
      @globals.each_value do |s|
        next unless s.kind == SHARED && s.file.as_needed && !s.file.used
        s.kind = UNDEF
        s.file = nil
        s.version = nil
      end
      @dynamic = true unless @libraries.empty?
    end

    # What a library of the program needs has to be somewhere: in the program, in its libraries, or in those that they need. A
    # library that needs one which is not found here is left alone: it may be there when the program runs.
    def check_libraries(all)
      @libraries.each do |file|
        missing = file.required.select { |name| @globals[name].kind < SHARED && !linker_symbol?(@globals[name]) }.uniq
        next if missing.empty?
        seen = {}
        work = [file] + @libraries
        until work.empty? || missing.empty?
          f = work.shift
          next if seen.key?(f.soname)
          seen[f.soname] = true
          missing -= f.names
          missing -= f.hidden.map { |n, _| n[/\A[^@]*/] } unless missing.empty?
          break if missing.empty?
          f.needed.each do |soname|
            next if seen.key?(soname)
            known = all.find { |l| l.soname == soname } || needed_library(f, soname)
            if known.nil?
              missing = []
              break
            end
            work << known
          end
        end
        missing.each { |name| error("undefined symbol #{name}, used in #{file.name}") }
      end
    end

    LIBRARY_DIRS = %w[/lib64 /usr/lib64 /lib /usr/lib /usr/local/lib].freeze

    def needed_library(file, soname)
      own = file.runpath.split(":").map { |d| d.gsub(/\$(ORIGIN|\{ORIGIN\})/) { File.dirname(file.name) } }
      dirs = @o.link_paths + @o.runpaths + own + ENV.fetch("LD_LIBRARY_PATH", "").split(":") + @o.paths +
             (machine_dirs + LIBRARY_DIRS).map { |d| @o.sysroot + d }
      dirs.each do |d|
        path = File.join(d, soname)
        next if d.empty? || !File.file?(path)
        data = File.binread(path)
        @read_files[path] = true
        return SharedFile.new(path, data) if data.start_with?("\x7fELF\x02\x01".b) && data.byteslice(18, 2).unpack1("v") == @machine
      end
      nil
    rescue Error
      nil
    end

    # GROUP ( a b ) and INPUT ( a b ), what libm.a and libc.so are, with AS_NEEDED ( c ) in them
    def read_script(path, text, whole)
      text = text.gsub(%r{/\*.*?\*/}m, " ").gsub(/AS_NEEDED\s*\(([^)]*)\)/) { $1.split.map { |f| "@#{f}" }.join(" ") }
      text = text.gsub(/OUTPUT_FORMAT\s*\([^)]*\)/, " ")
      rest = text.gsub(/(GROUP|INPUT)\s*\(([^)]*)\)/) do
        $2.split.each do |f|
          before = @as_needed
          if f.start_with?("@")
            f = f[1..]
            # -static: a file there is a shared library's (libc.so's ld-linux), but -lNAME is the archive, read in its
            # place in the order as GNU ld reads it (what comes before a later archive defines the names first)
            next if @o.static && !f.start_with?("-l")
            @as_needed = true
          end
          if f.start_with?("-l") then read_file(find_library(f[2..]), whole)
          elsif f.start_with?("/") && File.file?(@o.sysroot + f) then read_file(@o.sysroot + f, whole)
          elsif File.file?(f) then read_file(f, whole)
          elsif File.file?(File.join(File.dirname(path), f)) then read_file(File.join(File.dirname(path), f), whole)
          else read_file(find_library(":#{f}"), whole)
          end
          @as_needed = before
        end
        " "
      end
      raise Unsupported, "#{path}: neither an object, an archive nor a script of GROUP and INPUT" unless rest.strip.empty?
    end

    def add_archive(archive, whole)
      if whole
        archive.each_member { |at| @loads << [archive, at, nil] }
        return
      end
      archive.each_name do |name, at|
        s = global(name)
        @o.undefined << name if !@o.undefined_globs.nil? && s.kind < SHARED && @o.undefined_globs.match?(name) && !@o.undefined.include?(name)
        reference(s, false) if @o.undefined.include?(name)
        next unless s.kind == UNDEF
        if s.weak_ref && !s.wanted
          s.kind = LAZY
          s.archive = archive
          s.member = at
        else
          # (read now, as a member often defines names that are further on in the index too: COMDAT and weak ones)
          @loads << [archive, at, s]
          drain
        end
      end
    end

    def drain
      until @loads.empty?
        archive, at, s = @loads.shift
        next unless s.nil? || s.kind < SHARED # (another member has defined it meanwhile)
        obj = archive.member(at)
        add_object(obj) unless obj.nil?
      end
    end

    # A reference to a global: an archive's member that defines it is read, but not for a weak reference.
    def reference(s, weak)
      return if weak
      s.weak_ref = false
      @loads << [s.archive, s.member, s] if s.kind == LAZY
    end

    # The first object says what machine the program is for
    def take_machine(obj)
      if @objects.empty?
        @riscv = obj.machine == RISCV
        @machine = obj.machine
        @elf_flags = obj.elf_flags
        @rv32 = obj.rv32
        @o.elf32 = @rv32 if @o.elf32.nil?
        raise Error, "#{obj.name}: an object of #{@rv32 ? 32 : 64} bits for a link of #{@rv32 ? 64 : 32}" if @riscv && @o.elf32 != @rv32
        check_rv32 if @rv32
        return
      end
      raise Error, "#{obj.name}: an object for another machine than #{@objects[0].name}" if (obj.machine == 243) != @riscv
      return unless @riscv
      raise Error, "#{obj.name}: an object of #{obj.rv32 ? 32 : 64} bits, unlike #{@objects[0].name}" if obj.rv32 != @rv32
      raise Error, "#{obj.name}: its float ABI is not that of #{@objects[0].name}" if obj.elf_flags & 14 != @elf_flags & 14
      @elf_flags |= obj.elf_flags
    end

    # What rv32 is not linked for (nfld-elf32.rb)
    def check_rv32
      what = if @o.shared || @o.pie then "shared libraries and position-independent programs"
             elsif @o.relocatable then "-r"
             elsif @o.emit_relocs then "--emit-relocs"
             elsif @o.gdb_index then "--gdb-index"
             elsif @o.compress_debug then "--compress-debug-sections"
             elsif @o.debug_file then "--separate-debug-file"
             end
      raise Unsupported, "rv32: #{what}: not supported" unless what.nil?
    end

    def add_object(obj)
      puts obj.name if @o.trace
      @read_files[obj.from_path] = true unless obj.from_path.nil?
      check_machine(obj)
      obj.tables = [] unless @o.wrapper.nil? || @o.relocatable
      obj.read(@groups, @group_names)
      take_machine(obj)
      return add_trees(obj) unless obj.tables.nil? || obj.tables.empty?
      @objects << obj
      @o.exec_stack = true if obj.exec_stack
      traced = @o.traced.empty? ? nil : @o.traced
      table = obj.symtab # (nil when the words are read where they are: SYMBOLS_IN_PLACE)
      data = obj.data
      first = obj.symtab_at
      # The compiled linker has a table of the names that it has met in objects, each with its symbol's number in @met_symbols: a
      # name is looked up there where it is in the file, and most are found (a C++ program's objects name the same
      # symbols over and over), with no String made and no look in @globals. Only for a name that is its symbol's: not one
      # with a version (name@VERSION is another symbol defined than undefined), not with --wrap, and -y prints each.
      names = traced.nil? && @o.wraps.empty? ? @met : nil
      strtab = obj.strtab
      i = obj.first_global
      while i < obj.nsyms
        w = table.nil? ? data.byteslice(first + 24 * i, 8).unpack1("Q<") : table[3 * i]
        known = names.nil? ? -1 : NfldCodec.names_find(names, data, strtab + (w & 0xffffffff))
        if known >= 0
          s = @met_symbols[known]
        else
          name = obj.name_at(w)
          version = nil
          if @o.relocatable && w >> 48 != 0 then nil # (its name as it is)
          elsif w >> 48 != 0 && name.include?("@") # (.symver: name@VERSION, or name@@VERSION for the one that `name` means)
            name, version = name.split(/@+/, 2) if name.include?("@@")
            version ||= name[/@(.*)/, 1]
          elsif w >> 48 == 0 && !@o.wraps.empty?
            name = wrapped(name)
          end
          s = global(name)
          puts "#{obj.name}: #{w >> 48 == 0 ? "reference to" : "definition of"} #{name}" if !traced.nil? && traced.key?(name)
          s.defined_version = version unless version.nil?
          unless names.nil? || version || name.include?("@")
            known = NfldCodec.names_add(names, name, 0)
            @met_symbols[known < 0 ? -1 - known : known] = s
          end
        end
        obj.symbols[i] = s
        weak = w >> 36 & 15 == 2
        s.unique = true if w >> 36 & 15 == 10
        s.pcs = true if w >> 47 & 1 == 1
        shndx = w >> 48
        other = w >> 40 & 3
        s.other = other if other != 0 && (s.other == 0 || other < s.other)
        reserved = shndx >= 0xff00 && shndx != SHN_XINDEX
        section = shndx == 0 || reserved ? nil : obj.sections[obj.section_index(i, w)]
        if shndx == 0 || (!reserved && (section.nil? || !section.live)) # (a dropped group's: the kept one defines it)
          s.type = STT_TLS if @o.relocatable && s.kind < WEAK && w >> 32 & 15 == STT_TLS # (the next linker wants it said)
          reference(s, weak)
        else
          raise Error, "#{obj.name}: symbol #{s.name} in section #{shndx}" if reserved && shndx != SHN_ABS && shndx != SHN_COMMON
          value = table.nil? ? data.byteslice(first + 24 * i + 8, 8).unpack1("Q<") : table[3 * i + 1]
          value = Nfld.signed(value) if shndx == SHN_ABS
          size = table.nil? ? data.byteslice(first + 24 * i + 16, 8).unpack1("Q<") : table[3 * i + 2]
          define(s, obj, shndx == SHN_COMMON ? COMMON : weak ? WEAK : STRONG, section, value, size, w >> 32 & 15)
        end
        i += 1
      end
    end

    # --wrap=foo: a use of foo is of __wrap_foo, and one of __real_foo is of foo.
    def wrapped(name)
      return "__wrap_#{name}" if @o.wraps.key?(name)
      name.start_with?("__real_") && @o.wraps.key?(name[7..]) ? name[7..] : name
    end

    def define(s, obj, kind, section, value, size, type)
      return if s.assigned
      if s.kind == STRONG && kind == STRONG
        return if @o.muldefs || (s.obj.equal?(obj) && s.section.equal?(section) && s.value == value)
        error("duplicate symbol #{s.name}: #{s.obj.name} and #{obj.name}")
        return
      end
      if s.kind == COMMON && kind == COMMON
        s.value = value if value > s.value # (a common's value is its alignment)
        s.size = size if size > s.size
        return
      end
      return if s.kind >= kind
      s.kind = kind
      s.file = nil
      s.version = nil
      s.obj = obj
      s.section = section
      s.value = value
      s.size = size
      s.type = type
    end

    DEFSYM_NAME = /(?<![\w.$@])[A-Za-z_.$][\w.$@]*/

    # --defsym: a number, or a symbol and numbers
    def assign_defsyms
      @o.defsyms.each do |name, text|
        s = @globals[name]
        s.value = 0
        s.section = nil
        text.scan(/([+-]?)\s*([\w.$@]+)|(\S)/) do |sign, word, bad|
          raise Unsupported, "--defsym #{name}=#{text}: only symbols and numbers, added" if !bad.nil?
          if word.match?(/\A\d/)
            s.value += sign == "-" ? -Integer(word) : Integer(word)
          else
            of = @globals[word]
            raise Error, "--defsym #{name}=#{text}: #{word} is not defined in an object" if of.kind < WEAK || of.equal?(s)
            raise Unsupported, "--defsym #{name}=#{text}: only one symbol, added" if sign == "-" || !s.section.nil?
            s.section = of.section
            s.value += of.value
            s.size = of.size
            s.type = of.type
            s.obj = of.obj
          end
        end
      end
    end

    # Which names others see, and with what version: --version-script, --dynamic-list and --exclude-libs
    def name_versions
      script = @o.version_script
      lists = @o.dynamic_lists
      excluded = @o.excluded
      known = {}
      script&.versions&.each { |name, _| known[name] = true }
      @globals.each_value do |s|
        next if s.kind < WEAK
        name = s.plain_name
        unless s.defined_version.nil?
          s.defined_version = nil unless @shared
          error("#{s.name}: no version #{s.defined_version} in a --version-script") if @shared && !known.key?(s.defined_version)
          next
        end
        if !script.nil? && script.match?(name)
          v = script.version(name)
          if v == :local then s.other = 2
          elsif @shared then s.defined_version = v
          end
        end
        s.listed = true if !lists.nil? && lists.match?(name)
        s.listed = true if @o.dynamic_data && s.type == 1
        next if excluded.empty? || s.obj.nil? || s.obj.archive.nil?
        s.other = 2 if s.other == 0 && (excluded.include?("ALL") || excluded.include?(s.obj.archive))
      end
      check
    end

    # ---- --gc-sections

    # Drops the sections that nothing reaches from the entry, the names others see, the constructors and the notes.
    def collect_garbage
      work = []
      @named = {}  # the sections with a C name, which __start_NAME and __stop_NAME reach
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !s.live
          if s.name == ".eh_frame"
            split_eh_frame(s)
            s.marked = true
            eh_functions(s)
          elsif s.flags & SHF_ALLOC != 0
            (@named[s.name] ||= []) << s if s.name.match?(/\A[A-Za-z_]\w*\z/)
            mark(s, work) if root?(s)
          end
        end
      end
      kept_names.each do |name|
        s = @globals[name]
        mark(s.section, work) if !s.nil? && s.kind >= WEAK
      end
      @globals.each_value { |s| mark(s.section, work) if s.kind >= WEAK && visible?(s) }
      until work.empty?
        s = work.pop
        follow(s.obj, s.rela[0], s.rela[0] + s.rela[1], work) unless s.rela.nil?
        s.functions&.each do |eh, rec|
          next if rec.live
          rec.live = true
          table = eh.rela[0] # (a record's relocations are places in its words: eight bytes each)
          follow(eh.obj, table + 8 * rec.rel_from, table + 8 * rec.rel_to, work)
          next if rec.cie.live
          rec.cie.live = true
          follow(eh.obj, table + 8 * rec.cie.rel_from, table + 8 * rec.cie.rel_to, work)
        end
      end
      sweep
    end

    def kept_names = [@o.entry, @o.init_name, @o.fini_name] + @o.undefined

    def root?(s)
      return true if s.flags & SHF_GNU_RETAIN != 0 || (s.type >= 14 && s.type <= 16) || (s.type == SHT_NOTE && s.group.nil?)
      s.name == ".init" || s.name == ".fini" || s.name.start_with?(".ctors", ".dtors", ".init_array", ".fini_array", ".preinit_array")
    end

    # Hands .eh_frame's records to the sections of their functions: they live as these do.
    def eh_functions(s)
      rels = relocations(s)
      s.records.each do |rec|
        next if rec.rel_from == rec.rel_to && rec.cie.nil? && rec.size == 4 # (the end)
        if !rec.cie.nil? && rec.live
          of = s.obj.symbol(rels[rec.rel_from + 1] >> 32).section
          (of.functions ||= []) << [s, rec] unless of.nil?
        end
        rec.live = false
      end
    end

    def mark(s, work)
      return if s.nil? || s.marked || !s.live
      s.marked = true
      work << s
      s.group&.each { |m| mark(m, work) }
      s.followers&.each { |m| mark(m, work) }
    end

    # Marks what the relocations in obj's bytes at ... stop refer to. Only each one's symbol is read, the high half of its
    # second word: an Array of every table's words would be most of the pass.
    def follow(obj, at, stop, work)
      data = obj.data
      last = -1
      while at < stop
        n = data.getbyte(at + 12) | data.getbyte(at + 13) << 8 | data.getbyte(at + 14) << 16 | data.getbyte(at + 15) << 24
        at += 24
        next if n == last
        last = n
        sym = obj.symbol(n)
        if !sym.section.nil?
          mark(sym.section, work) unless sym.section.marked
        elsif @o.keep_boundaries && sym.kind < WEAK && !sym.name.nil?
          name = boundary(sym.name)
          @named.delete(name)&.each { |s| mark(s, work) } unless name.nil?
        end
      end
    end

    # What is not loaded stays, but not with a group that goes.
    def sweep
      @objects.each do |obj|
        dropped = false
        obj.sections.each do |s|
          next if s.nil? || !s.live || s.marked
          next if s.flags & SHF_ALLOC == 0 && (s.group.nil? || s.group.none? { |m| m.flags & SHF_ALLOC != 0 })
          s.live = false
          dropped = true
          $stderr.puts "nfld: removing unused section #{s.name} in #{obj.name}" if @o.print_gc
        end
        obj.symbols.each { |sym| drop(sym) if !sym.nil? && !sym.section.nil? && !sym.section.live } if dropped
      end
    end

    def drop(sym)
      sym.kind = UNDEF
      sym.section = nil
      sym.weak_ref = false
    end

    # ---- identical code folding (--icf)

    # Functions' sections with the same bytes, relocations and unwind information become one. What they refer to is compared by
    # the classes of equal sections, which are split until nothing changes, so functions that call each other fold too.
    # With --icf=safe a function whose address is used as a value stays apart (address_taken).
    def fold_identical
      list = []
      place = {} # a candidate section -> its number
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !foldable?(s)
          place[s] = list.size
          list << s
        end
      end
      return if list.size < 2
      unwind = unwind_records(place)
      taken = @o.icf == :safe ? address_taken(place) : {}
      ids = {}
      @told = {}
      tables = {}
      kinds = {}
      classes = []
      refs = [] # by section: the candidates that it refers to
      list.each_with_index do |s, n|
        if taken.key?(s)
          refs << []
          classes << (kinds["own #{n}"] ||= kinds.size)
          next
        end
        uses = []
        key = "#{Nfld.out_name(s.name)} #{s.flags} #{s.size} ".b
        key << fold_targets(s.obj, relocations(s), 0, nil, 0, place, ids, uses)
        unwind[n]&.each do |eh, rec|
          rels = (tables[eh] ||= relocations(eh)) # (unpacked once: each function has a record in the same table)
          key << "|" << fold_record(eh, rec.cie, rels, rec.cie.rel_from, place, ids, uses)
          key << "|" << fold_record(eh, rec, rels, rec.rel_from + 3, place, ids, uses) # (without the function's address)
        end
        key << " " << s.obj.bytes(s)
        refs << uses
        classes << (kinds[key] ||= kinds.size)
      end
      split_classes(classes, refs, kinds.size)
      @told = nil
      fold(list, classes, unwind)
    end

    # Splits the classes whose members refer to different classes until none does. A section alone in its class stays so, and
    # is not looked at again.
    def split_classes(classes, refs, count)
      loop do
        sizes = {}
        classes.each { |c| sizes[c] = (sizes[c] || 0) + 1 }
        kinds = {}
        split = {} # a member's new class
        classes.each_with_index do |c, n|
          next if sizes[c] == 1
          key = "#{c}".dup
          refs[n].each { |m| key << " " << classes[m].to_s }
          split[n] = (kinds[key] ||= count + kinds.size)
        end
        parts = sizes.count { |_, size| size > 1 }
        split.each { |n, c| classes[n] = c }
        break if kinds.size == parts
        count += kinds.size
      end
    end

    # A function's section: not one that is reached by its name or its place
    def foldable?(s)
      s.live && s.type == SHT_PROGBITS && s.flags & (SHF_ALLOC | SHF_EXEC | SHF_WRITE) == (SHF_ALLOC | SHF_EXEC) && s.size > 0 &&
        s.flags & SHF_GNU_RETAIN == 0 && s.followers.nil? && s.name.start_with?(".text")
    end

    # By candidate: its .eh_frame records, [section, record]
    def unwind_records(place)
      found = {}
      @objects.each do |obj|
        obj.sections.each do |eh|
          next if eh.nil? || !eh.live || eh.name != ".eh_frame"
          split_eh_frame(eh) if eh.records.nil?
          rels = relocations(eh)
          eh.records.each do |rec|
            next if rec.cie.nil? || !rec.live || rec.rel_from == rec.rel_to
            of = place[eh.obj.symbol(rels[rec.rel_from + 1] >> 32).section]
            (found[of] ||= []) << [eh, rec] unless of.nil?
          end
        end
      end
      found
    end

    # The candidates whose address may be told from another's: a name that other files see, or a use that is no direct call
    def address_taken(place)
      taken = {}
      mark = ->(sym) { taken[sym.section] = true if !sym.nil? && !sym.section.nil? && place.key?(sym.section) }
      place.each_key { |s| taken[s] = true if own_address?(s) }
      kept_names.each { |name| mark.(@globals[name]) }
      @globals.each_value { |s| mark.(s) if s.kind >= WEAK && (s.assigned || visible?(s)) }
      @o.defsyms.each { |_, text| text.scan(DEFSYM_NAME) { |name| mark.(@globals[name]) } }
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !s.live || s.rela.nil? || s.flags & SHF_ALLOC == 0 || s.name == ".eh_frame"
          rels = relocations(s)
          i = 0
          while i < rels.size
            mark.(obj.symbol(rels[i + 1] >> 32)) unless call?(s, rels[i], rels[i + 1] & 0xffffffff)
            i += 3
          end
        end
      end
      taken
    end

    # Whether a section's code may take the address of its own code: that needs no relocation (x86-64's lea and AArch64's adr
    # relative to the instruction; RISC-V's auipc always has one). Bytes that only look like them keep a section apart too.
    def own_address?(s)
      return false if @riscv
      data = s.obj.bytes(s)
      if @machine == AARCH64
        data.unpack("V*").each_with_index do |word, i|
          next unless word & 0x9f000000 == 0x10000000
          off = (word >> 5 & 0x7ffff) << 2 | (word >> 29 & 3)
          off -= 0x200000 if off >= 0x100000
          to = 4 * i + off
          return true if to >= 0 && to < s.size
        end
        return false
      end
      at = data.index("\x8d".b)
      places = nil # (where s's relocations are, read once and only if a byte looks like a lea)
      until at.nil?
        if at + 6 <= s.size && data.getbyte(at + 1) & 0xc7 == 5
          to = at + 6 + data.byteslice(at + 2, 4).unpack1("l<")
          if to >= 0 && to < s.size
            places ||= relocated_places(s)
            return true unless places.key?(at + 2)
          end
        end
        at = data.index("\x8d".b, at + 1)
      end
      false
    end

    def relocated_places(s)
      places = {}
      rels = relocations(s)
      i = 0
      while i < rels.size
        places[rels[i]] = true
        i += 3
      end
      places
    end

    # Whether a relocation is a call's or a jump's
    def call?(s, off, type)
      return false if s.flags & SHF_EXEC == 0
      return type == 282 || type == 283 if @machine == AARCH64 # JUMP26, CALL26
      return (type >= 16 && type <= 19) || type == 44 || type == 45 || type == 51 || type == 43 if @riscv # (and RELAX, ALIGN)
      return false unless (type == 2 || type == 4) && off > 0 # PC32, PLT32
      data = s.obj.bytes(s)
      op = data.getbyte(off - 1)
      op == 0xe8 || op == 0xe9 || (off > 1 && data.getbyte(off - 2) == 0x0f && op & 0xf0 == 0x80) # call, jmp, jCC
    end

    # An .eh_frame record's bytes and what it refers to, from the relocation number `from`
    def fold_record(eh, rec, rels, from, place, ids, uses)
      bytes = eh.obj.data.byteslice(eh.pos + rec.pos, rec.size)
      bytes[4, 4] = "" # (the CIE's id, or where an FDE's CIE is)
      fold_targets(eh.obj, rels, from, rec.rel_to, rec.pos, place, ids, uses) << " " << bytes
    end

    # The relocations rels[from...to] as bytes that are equal for equal references; the candidates referred to go to uses.
    # Each symbol is described once (@told): a large section has many thousand relocations against few of them.
    def fold_targets(obj, rels, from, to, base, place, ids, uses)
      to ||= rels.size
      text = "".b
      while from < to
        info = rels[from + 1]
        text << [rels[from] - base, info & 0xffffffff, rels[from + 2]].pack("q<q<q<")
        if info >> 32 == 0
          text << "- "
        else
          sym = obj.symbol(info >> 32)
          told = (@told[sym] ||= fold_told(sym, place, ids))
          text << told[0]
          uses << told[1] unless told[1].nil?
        end
        from += 3
      end
      text
    end

    # [what a relocation against sym says of it, the candidate it is in or nil]
    def fold_told(sym, place, ids)
      return ["n#{ids[sym] ||= ids.size} ", nil] if sym.kind < WEAK || sym.kind == SHARED || sym.type == STT_IFUNC || preemptible?(sym)
      return ["a#{sym.value} ", nil] if sym.section.nil?
      candidate = place[sym.section]
      return ["c#{sym.value} ", candidate] unless candidate.nil?
      ["s#{ids[sym.section] ||= ids.size}+#{sym.value} ", nil]
    end

    # Each class's first section stays; the symbols of the others go to it, and their unwind information goes.
    def fold(list, classes, unwind)
      first = {}
      into = {} # a section that goes -> the one that stays
      files = {}
      list.each_with_index do |s, n|
        keep = (first[classes[n]] ||= s)
        next if keep.equal?(s)
        into[s] = keep
        files[s.obj] = true
        keep.align = s.align if s.align > keep.align
        unwind[n]&.each { |_, rec| rec.live = false }
        $stderr.puts "nfld: folding section #{s.name} of #{s.obj.name} into #{keep.name} of #{keep.obj.name}" if @o.print_icf
      end
      return if into.empty?
      files.each_key do |obj|
        i = 1
        while i < obj.first_global
          obj.symbol(i)
          i += 1
        end
        obj.symbols.each { |sym| sym.section = into[sym.section] if !sym.nil? && into.key?(sym.section) }
      end
      @globals.each_value { |sym| sym.section = into[sym.section] if into.key?(sym.section) }
      into.each_key { |s| s.live = false }
    end

    def make_common
      @globals.each_value do |s|
        next unless s.kind == COMMON
        tls = s.type == STT_TLS
        s.section = Section.new(s.obj, common_name(tls), SHT_NOBITS, SHF_ALLOC | SHF_WRITE | (tls ? SHF_TLS : 0), s.size, s.value, 0)
        s.obj.sections << s.section
        s.value = 0
        s.kind = STRONG
      end
    end

    def common_name(tls) = tls ? ".tbss" : ".bss"

    # ---- the output sections

    # Read-only data, code, what is read-only after the start (RELRO), then data; .bss last, and what is not loaded after it.
    def rank(name, type, flags)
      return 90 if flags & SHF_ALLOC == 0
      if flags & SHF_EXEC != 0
        raise Unsupported, "section #{name} is writable and executable" if flags & SHF_WRITE != 0
        return { ".init" => 20, ".plt" => 21, ".text" => 22, ".fini" => 24 }[name] || 23
      end
      if flags & SHF_WRITE == 0
        return 1 if type == SHT_NOTE
        return { ".interp" => 0, ".hash" => 2, ".gnu.hash" => 2, ".gnu.version_d" => 6, ".dynsym" => 3, ".dynstr" => 4, ".gnu.version" => 5, ".gnu.version_r" => 6,
                 ".rela.dyn" => 7, ".relr.dyn" => 7, ".rela.plt" => 8, ".rodata" => 10, ".eh_frame_hdr" => 12, ".eh_frame" => 13 }[name] || 11
      end
      return type == SHT_NOBITS ? 31 : 30 if flags & SHF_TLS != 0
      return 38 + (type == SHT_NOBITS ? 12 : 0) if name == ".got" # (its rank, and no .got of NOBITS)
      r = { ".preinit_array" => 32, ".init_array" => 33, ".fini_array" => 34, ".ctors" => 35, ".dtors" => 36, ".data.rel.ro" => 37,
            ".dynamic" => 37 }[name]
      return r unless r.nil?
      if @riscv # (the small data beside each other, where gp reaches it)
        return 45 if name == ".sdata"
        return 48 if name == ".sbss"
      end
      type == SHT_NOBITS ? 50 : 40
    end

    def relro?(out) = @o.relro && out.rank >= 30 && out.rank < 40

    def out_section(name, type, flags)
      out = @by_name[name]
      if out.nil?
        out = OutSection.new(name, type, flags & (SHF_WRITE | SHF_ALLOC | SHF_EXEC | SHF_TLS), rank(name, type, flags))
        @by_name[name] = out
        @outs << out
      elsif (out.flags ^ flags) & SHF_ALLOC != 0
        raise Unsupported, "section #{name} is loaded in one file and not in another"
      elsif out.flags | flags & 0x407 != out.flags || (out.type == SHT_NOBITS && type != SHT_NOBITS)
        out.flags |= flags & 0x407
        out.type = type if out.type == SHT_NOBITS
        out.rank = rank(name, out.type, out.flags)
      end
      out
    end

    # --reverse-sections, --shuffle-sections: the order of the files' sections, but where the order is what they mean
    def reorder
      seed = @o.shuffle
      @outs.each do |out|
        next if out.name.start_with?(".init", ".fini", ".ctors", ".dtors", ".preinit_array", ".eh_frame", ".note")
        out.inputs.reverse! if @o.reverse
        next if seed.nil?
        i = out.inputs.size - 1
        while i > 0
          seed = (seed * 1103515245 + 12345) & 0x3fffffff
          j = (seed >> 8) % (i + 1)
          out.inputs[i], out.inputs[j] = out.inputs[j], out.inputs[i]
          i -= 1
        end
      end
    end

    def add_input(s)
      name = !@o.unique.nil? && @o.unique.match?(s.name) ? s.name : Nfld.out_name(s.name)
      s.out = out_section(name, s.type == SHT_UNWIND ? SHT_PROGBITS : s.type, s.flags)
      s.out.inputs << s
      s.out.align = s.align if s.align > s.out.align
    end

    def assign
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !s.live
          if s.flags & SHF_ALLOC == 0
            next if @o.strip > 0 && s.name.start_with?(".debug", ".zdebug", ".stab", ".line", ".gdb_index")
            next if s.type != SHT_PROGBITS && s.type != SHT_NOTE
            next if s.name.start_with?(".gnu.warning.") # (a text ld prints when the function is used)
            next if s.name == ".comment" && !@by_name[".comment"].nil? # (one file's says what the compiler is)
          end
          add_input(s)
        end
      end
      # the constructors with a priority (.init_array.00101) before the others, by it
      @outs.each do |out|
        next unless out.rank.between?(32, 34)
        keyed = out.inputs.each_with_index.map { |s, i| [s.name.count(".") > 1 ? s.name[/\d+\z/].to_i : 65536, i, s] }
        out.inputs = keyed.sort_by { |k, i, _| k * 0x1000000 + i }.map(&:last)
      end
      reorder if @o.reverse || !@o.shuffle.nil?
      eh = @by_name[".eh_frame"]
      @eh_sections = eh.nil? ? [] : eh.inputs
      @eh_sections.each do |s|
        split_eh_frame(s) if s.records.nil?
        close_eh_frame(s)
      end
    end

    # The string sections of an output section become one for each alignment and size of a character, which has each string once,
    # and so do those of constants (.rodata.cst16) for each size.
    def merge_strings
      moved = {} # (the files whose symbols may be in one)
      @outs.each do |out|
        kinds = {}
        out.inputs.each do |s|
          (kinds[s.align * 0x20000 + [s.entsize, 1].max * 2 + (s.flags & SHF_STRINGS == SHF_STRINGS ? 1 : 0)] ||= []) << s if mergeable?(s)
        end
        kinds.each_value do |list|
          next if list.size < 2 || (out.flags & SHF_ALLOC == 0 && few_equal?(list))
          merged = merge(list)
          list.each { |s| moved[s.obj] = true }
          out.inputs = out.inputs.filter_map { |s| s.equal?(list[0]) ? merged : s.strings.nil? ? s : nil }
        end
      end
      moved.each_key { |obj| move_symbols(obj) }
    end

    # When one file has nearly all of the debug information, little of it is there twice (a compiler writes a string once),
    # and to look at each string takes longer than the rest of the link.
    def few_equal?(list)
      most = list.map(&:size).max
      4 * (list.sum(&:size) - most) < most
    end

    def mergeable?(s)
      return false if s.flags & 0x10 == 0 || s.flags & SHF_WRITE != 0 || s.type != SHT_PROGBITS || !s.rela.nil? || s.size == 0 || !s.strings.nil?
      n = s.entsize
      return n <= 1 ? s.obj.ends_in_zero?(s) : n <= 4 && s.size % n == 0 && zero_unit?(s, n) if s.flags & SHF_STRINGS == SHF_STRINGS
      n > 0 && n <= 0xffff && s.size % n == 0 && n % s.align == 0 && s.flags & SHF_ALLOC != 0
    end

    # Whether the last character, of n bytes, is 0
    def zero_unit?(s, n) = s.packed == 0 && s.obj.data.byteslice(s.pos + s.size - n, n) == "\0".b * n

    def merge(list)
      first = list[0]
      align = first.align
      data = "".b
      taken = {}
      unit = first.entsize < 1 ? 1 : first.entsize
      constants = first.flags & SHF_STRINGS != SHF_STRINGS
      list.each do |s|
        raise Error, "#{s.obj.name}: #{s.name} is not made of strings" unless constants || s.obj.bytes(s).getbyte(-1) == 0
      end
      jobs = merge_jobs(list)
      size = list.sum(&:size)
      table = size < StringPlaces::NEW ? NfldCodec.strs_new(align, unit, constants ? 1 : 0, 0) : nil # (nil: CRuby's linker)
      if !table.nil?
        data = merge_native(list, jobs, table, unit, constants)
      elsif jobs > 1
        merge_apart(list, jobs, unit, constants, data, taken)
      else
        list.each { |s| merge_section(s, unit, constants, align, data, taken) }
      end
      merged = Section.new(nil, first.name, SHT_PROGBITS, first.flags, data.bytesize, align, 0)
      merged.data = data
      merged.sources = list
      merged.out = first.out
      merged
    end

    # merge and merge_apart with the table of nfld-codec.c in the Hash's place (the compiled linker's; NfldCodec.strs_new
    # gives nil under CRuby): the same strings at the same places, with no String made for a string of the input. A
    # section's places are the words that the table gives (StringPlaces#looked_up).
    def merge_native(list, jobs, table, unit, constants)
      from = 0
      runs = []
      if jobs > 1
        share = list.sum(&:size) / (4 * jobs) + 1
        size = 0
        while from < list.size && size < share
          size += list[from].size
          from += 1
        end
        size = 0
        first = from
        at = from
        while at < list.size
          size += list[at].size
          at += 1
          next if size < share && at < list.size
          runs << [first, at]
          first = at
          size = 0
        end
      else
        from = list.size
      end
      none = ""
      (0...from).each do |i|
        s = list[i]
        s.strings = StringPlaces.new.looked_up(string_words(table, nil, s), none)
      end
      found = ParallelMap.map(runs, jobs) { |run| new_words(list, run[0], run[1], table, unit, constants) }
      found.each_with_index do |(strings, parts), n|
        places = NfldCodec.strs_add(table, strings, 0, strings.bytesize)
        parts.each_with_index { |words, i| list[runs[n][0] + i].strings = StringPlaces.new.looked_up(words, places) }
      end
      NfldCodec.strs_take(table).b
    end

    # The words of a section's strings: where each starts and its place in `table`, which takes those it lacks, or with
    # `others` its number there (and StringPlaces::NEW), `table` being only read. (They are read by NfldCodec.strs_place
    # alone, so they stay as C gave them: no .b, which would copy them.)
    def string_words(table, others, s)
      return others.nil? ? NfldCodec.strs_add(table, s.obj.data, s.pos, s.pos + s.size) : NfldCodec.strs_find(table, others, s.obj.data, s.pos, s.pos + s.size) if s.packed == 0
      text = s.obj.bytes(s)
      others.nil? ? NfldCodec.strs_add(table, text, 0, text.bytesize) : NfldCodec.strs_find(table, others, text, 0, text.bytesize)
    end

    # new_strings by the table: [the strings that it lacks, one after another; each section's words]
    def new_words(list, from, to, table, unit, constants)
      others = NfldCodec.strs_new(1, unit, constants ? 1 : 0, 1)
      parts = []
      while from < to
        parts << string_words(table, others, list[from])
        from += 1
      end
      [NfldCodec.strs_take(others).b, parts]
    end

    # Puts a string that is not yet in the merged section at its end; gives its place
    def keep_string(string, align, data, taken)
      to = Nfld.align(data.bytesize, align)
      data << "\0".b * (to - data.bytesize) if to > data.bytesize
      data << string
      taken[string] = to
    end

    def merge_section(s, unit, constants, align, data, taken)
      text = s.obj.bytes(s)
      places = StringPlaces.new
      at = 0
      while at < s.size
        stop = constants ? at + unit : unit == 1 ? text.index("\0", at) + 1 : wide_end(text, at, unit)
        string = text.byteslice(at, stop - at)
        places.add(at, taken[string] || keep_string(string, align, data, taken))
        at = stop
      end
      s.strings = places
    end

    MERGE_APART = 1 << 20 # (bytes of strings from which several processes pay for themselves)

    def merge_jobs(list)
      size = list.sum(&:size)
      return 1 if size < MERGE_APART || size >= StringPlaces::NEW # (a place and NEW are told apart in 32 bits)
      [@o.jobs || Nfld.processors, list.size].min
    end

    # merge by several processes. This one takes the first sections, as much as each of the others takes at a time: files of
    # one program have mostly the same strings (those of the headers they share), and the others then send back only what
    # these did not have, with the places of the rest. What they send is put together in the order of the sections, so each
    # string is where one process alone would have put it.
    def merge_apart(list, jobs, unit, constants, data, taken)
      align = list[0].align
      share = list.sum(&:size) / (4 * jobs) + 1 # (a process that is done early takes another run)
      from = 0
      size = 0
      while from < list.size && size < share
        merge_section(list[from], unit, constants, align, data, taken)
        size += list[from].size
        from += 1
      end
      runs = [] # [first section, the one after the last]
      size = 0
      first = from
      while from < list.size
        size += list[from].size
        from += 1
        next if size < share && from < list.size
        runs << [first, from]
        first = from
        size = 0
      end
      found = ParallelMap.map(runs, jobs) { |run| new_strings(list, run[0], run[1], unit, constants, taken) }
      found.each_with_index do |(strings, parts), n|
        places = strings.map { |string| taken[string] || keep_string(string, align, data, taken) }
        parts.each_with_index do |words, i|
          section = list[runs[n][0] + i]
          section.strings = StringPlaces.new.packed(section, unit, constants, words, places)
        end
      end
    end

    # The strings of list[from...to] that `taken` has no place for, and for each of those sections its strings' words: the
    # place, or NEW and which of the new strings it is
    def new_strings(list, from, to, unit, constants, taken)
      numbers = {}
      strings = []
      parts = []
      while from < to
        s = list[from]
        text = s.obj.bytes(s)
        words = []
        at = 0
        while at < s.size
          stop = constants ? at + unit : unit == 1 ? text.index("\0", at) + 1 : wide_end(text, at, unit)
          string = text.byteslice(at, stop - at)
          word = taken[string]
          if word.nil?
            word = numbers[string]
            if word.nil?
              word = numbers[string] = StringPlaces::NEW + strings.size
              strings << string
            end
          end
          words << word
          at = stop
        end
        parts << words.pack("V*")
        from += 1
      end
      [strings, parts]
    end

    def wide_end(text, at, n) = Nfld.wide_end(text, at, n)

    # The symbols of a merged section: a name's value is its string's new place. The section's own symbol stays 0, and the
    # relocations against it have the place in their addend (string_addend).
    def move_symbols(obj)
      table = obj.symtab
      data = obj.data
      first = obj.symtab_at
      if table.nil?
        marks = "\0".b * obj.sections.size
        obj.sections.each_with_index { |s, k| marks.setbyte(k, 1) if !s.nil? && !s.strings.nil? }
        some = NfldCodec.syms_in(data, first, obj.nsyms, marks) # (nil: CRuby's linker looks at every symbol)
        unless some.nil?
          k = 0
          while k < some.bytesize
            move_symbol(obj, some.byteslice(k, 4).unpack1("V"), table, data, first)
            k += 4
          end
          return
        end
      end
      i = 1
      while i < obj.nsyms
        move_symbol(obj, i, table, data, first)
        i += 1
      end
    end

    def move_symbol(obj, i, table, data, first)
      w = table.nil? ? data.byteslice(first + 24 * i, 8).unpack1("Q<") : table[3 * i]
      s = obj.sections[obj.section_index(i, w)]
      return if s.nil? || s.strings.nil? || w >> 32 & 15 == STT_SECTION
      sym = obj.symbol(i)
      sym.value = s.strings.merged_at(obj.sym_value(i)) if sym.section.equal?(s)
    end

    def string_addend(sym, addend) = sym.section.strings.merged_at(sym.value + addend) - sym.value

    # Whether the relocations against the symbol are to have string_addend's
    def merged?(sym) = sym.type == STT_SECTION && !sym.section.nil? && !sym.section.strings.nil?

    # The relocations of a section, three words each: the offset, the type and symbol, the addend. They are not kept: a large
    # link's would fill the memory.
    def relocations(s)
      return [] if s.rela.nil?
      s.obj.data.byteslice(s.rela[0], s.rela[1]).unpack("q<*")
    end

    # .eh_frame's records: an FDE of a function that was dropped with its group goes (close_eh_frame).
    def split_eh_frame(s)
      data = s.obj.data
      rels = relocations(s)
      records = []
      at_pos = {}
      pos = 0
      r = 0
      while pos + 4 <= s.size
        size = data.byteslice(s.pos + pos, 4).unpack1("V")
        raise Unsupported, "#{s.obj.name}: 64-bit .eh_frame record" if size == 0xffffffff
        if size == 0 # (the end: crtend.o's)
          rec = EhRecord.new(pos, 4, nil)
          rec.live = true
        else
          raise Error, "#{s.obj.name}: .eh_frame is cut off" if pos + 4 + size > s.size
          id = data.byteslice(s.pos + pos + 4, 4).unpack1("V")
          rec = EhRecord.new(pos, size + 4, id == 0 ? nil : at_pos[pos + 4 - id])
          raise Error, "#{s.obj.name}: an FDE in .eh_frame has no CIE" if id != 0 && rec.cie.nil?
          at_pos[pos] = rec if id == 0
          rec.rel_from = r
          r += 3 while r < rels.size && rels[r] < pos + size + 4
          rec.rel_to = r
          if id != 0 && rec.rel_from < r
            number = rels[rec.rel_from + 1] >> 32
            if !s.obj.dropped?(number) && s.obj.symbol(number).kind >= WEAK
              rec.live = true
              rec.cie.live = true
            end
          end
        end
        records << rec
        pos += rec.size
      end
      s.records = records
    end

    def close_eh_frame(s)
      to = 0
      s.records.each do |rec|
        next unless rec.live
        rec.new_pos = to
        to += rec.size
      end
      s.size = to
      s.align = 1 # (the files' records follow each other: four zero bytes between two files would be the end of the list)
    end

    # ---- what the relocations need

    # Whether the dynamic linker decides what the name is: a shared library's, or in a shared library any that others see.
    def preemptible?(sym)
      return false if sym.name.nil? || sym.linker
      return true if sym.kind == SHARED
      return false if !@shared || sym.other != 0
      return !linker_symbol?(sym) if sym.kind < WEAK
      return true if sym.listed
      function = sym.type == 2 || sym.type == STT_IFUNC
      return false if sym.kind == STRONG && (@o.nonweak || @o.nonweak_functions && function)
      !@o.list_binds && !@o.symbolic && !(@o.symbolic_functions && function)
    end

    # Whether the symbol's address moves with the program (an absolute value and an undefined weak name's 0 do not)
    def moves?(sym)
      sym.kind >= WEAK ? !sym.section.nil? || sym.linker : linker_symbol?(sym)
    end

    # What each relocation needs beside its own word.
    def scan
      places = scan_objects
      return @objects.each { |obj| scan_object(obj) } if places.nil?
      @objects.each_with_index do |obj, n|
        found = places[n]
        raise found if found.is_a?(StandardError)
        s = nil
        rels = nil
        after = -1 # the relocation that goes with the one before it (scan_one)
        k = 0
        while k < found.size
          i = found[k + 1]
          if i < 0 # (the section of those that follow)
            s = obj.sections[found[k]]
            rels = relocations(s)
            after = -1
          elsif i != after
            info = rels[i]
            type = info & 0xffffffff
            sym = obj.symbol(info >> 32)
            # (type 4 with a PLT entry: one more call of a library's function)
            after = i + 3 if !(type == 4 && sym.plt >= 0) && scan_one(obj, s, rels[i - 1], type, sym, rels[i + 1])
          end
          k += 2
        end
      end
    end

    # One object's relocations in one pass: what scan does with scan_places' list
    def scan_object(obj)
      obj.sections.each do |s|
        next if s.nil? || s.out.nil? || s.rela.nil? || s.flags & SHF_ALLOC == 0
        rels = relocations(s)
        i = 1
        n = rels.size
        # (.eh_frame's PC32 against a function that was dropped: scan_one has nothing to do, so no Symbol_ is made for it)
        dropped = !s.records.nil? && @machine == X86_64
        while i < n
          info = rels[i]
          type = info & 0xffffffff
          if dropped && type == 2 && obj.dropped?(info >> 32)
            i += 3
            next
          end
          sym = obj.symbol(info >> 32)
          gone = false
          if type == 4 && sym.plt >= 0 # (one more call of a library's function)
            i += 3
            next
          end
          if type > 8 || (@pic && type == (@riscv ? 2 : 1)) || sym.type == STT_IFUNC || sym.kind < WEAK || (@shared && !sym.name.nil?)
            gone = scan_one(obj, s, rels[i - 1], type, sym, rels[i + 1])
          end
          i += gone ? 6 : 3
        end
      end
    end

    SCAN_APART = 16 # (objects from which several threads pay for themselves)

    # By object: scan_places, or the error that it raised; nil when the objects are better scanned one after the other.
    # Nearly every relocation needs nothing, and finding that out reads of the other files only what nothing writes meanwhile
    # (the global symbols) and writes only the object's own local symbols, so the objects are dealt out to threads where the
    # runtime has them (ParallelMap.threads?). Only for RISC-V, whose objects have several relocations an instruction
    # (62 ms to 38 for a program of 3 MB); x86-64's are scanned in 6 ms, less than the threads take to start.
    def scan_objects
      jobs = [@o.jobs || Nfld.processors, @objects.size].min
      return nil if !@riscv || jobs < 2 || @objects.size < SCAN_APART || !ParallelMap.threads?
      ParallelMap.map(@objects, jobs) { |obj| scan_places(obj) }
    end

    # The relocations of obj that may need something beside their own word: [a section's number, -1] and then, for each of
    # them, [the section's number, where the relocation's symbol and type are in relocations(section)].
    def scan_places(obj)
      found = []
      quiet = riscv_quiet
      obj.sections.each_with_index do |s, k|
        next if s.nil? || s.out.nil? || s.rela.nil? || s.flags & SHF_ALLOC == 0
        rels = relocations(s)
        first = true
        i = 1
        n = rels.size
        while i < n
          info = rels[i]
          type = info & 0xffffffff
          sym = obj.symbol(info >> 32)
          needs = type > 8 || (@pic && type == (@riscv ? 2 : 1)) || sym.type == STT_IFUNC || sym.kind < WEAK || (@shared && !sym.name.nil?)
          # (RISC-V's types are nearly all above 8: those that need nothing of a symbol the program defines for itself)
          needs = false if needs && quiet[type] && sym.kind >= WEAK && sym.type != STT_IFUNC && (!@shared || sym.name.nil?)
          if needs
            found << k << -1 if first
            first = false
            found << k << i
          end
          i += 3
        end
      end
      found
    rescue StandardError => e
      e
    end

    # Gives true when the relocation after it goes too: a TLSGD or TLSLD sequence's call of __tls_get_addr.
    def scan_one(obj, s, at, type, sym, addend)
      return false if type == 0
      dyn = preemptible?(sym)
      return false if undefined?(obj, s, sym, dyn)
      return riscv_scan(obj, s, at, type, sym, addend, dyn) if @riscv
      case type
      when 1 then scan_word(obj, s, at, sym, addend, dyn)
      when 2, 10, 11, 12, 13, 14, 15, 24, 25
        if dyn then need_address(obj, s, sym, type)
        elsif @pic && (type == 10 || type == 11 || type == 12 || type == 14) && moves?(sym) then not_pic(obj, s, sym, type)
        end
      when 4 then need_plt(sym, :addr) if dyn
      when 9
        if sym.plt >= 0 && !dyn && sym.type == STT_IFUNC && s.packed == 0 && obj.data.getbyte(s.pos + at - 2) == 0x89
          sym.got = @plt[sym.plt][1] # (mov %rax, foo@GOTPCREL(%rip): the program itself fills in what foo's PLT entry jumps through)
        else need_got(sym)
        end
      when 41, 42 then need_got(sym) if relax_got(obj.data, s.pos + at, type, sym).nil?
      when 18, 23 then not_pic(obj, s, sym, type) if @shared || dyn
      when 19
        return true if !@shared && !dyn
        if @shared
          need_gd(sym)
          return false
        end
        need_gottp(sym)
        return true
      when 34
        if @shared then sym.desc = slots(sym, :desc, :zero) if sym.desc < 0
        elsif dyn then need_gottp(sym)
        end
      when 20
        return true unless @shared
        if @module_got < 0
          @module_got = @got.size
          @got << [nil, :module] << [nil, :zero]
        end
      when 22 then need_gottp(sym) if @shared || dyn || relax_gottp(obj.data, s.pos + at).nil?
      end
      false
    end

    # What does not depend on the relocation: an IFUNC's PLT entry, and whether the name is an error, as nothing defines it
    def undefined?(obj, s, sym, dyn)
      if sym.kind < SHARED && !linker_symbol?(sym)
        if !sym.weak_ref && s.records.nil? && !(dyn && @shared && !@o.defs)
          what = sym.name.nil? ? "a dropped section of the file" : sym.name
          text = "undefined symbol #{what}, used in #{obj.name}(#{s.name})"
          case @o.unresolved
          when :error
            # (one line for a name, with its first use: the twenty lines of a failed link then name twenty symbols)
            error(text) unless @missed.key?(what)
            @missed[what] = true
            return true
          when :warn
            $stderr.puts "nfld: warning: #{text}" unless @warned.key?(sym)
            @warned[sym] = true
          end
        end
      end
      if sym.type == STT_IFUNC && sym.kind >= WEAK && !dyn && sym.plt < 0
        sym.canonical = true
        need_plt(sym, :resolver)
      end
      false
    end

    def not_pic(obj, s, sym, type)
      error("#{obj.name}(#{s.name}): relocation #{type} against #{sym.name || "a local symbol"} needs an object compiled with " \
            "#{@shared ? "-fPIC" : "-fPIE"}")
    end

    # A 64-bit address in data: the dynamic linker writes it when the program can move or the name is another's.
    def scan_word(obj, s, at, sym, addend, dyn)
      return unless dyn || (@pic && moves?(sym))
      if s.flags & SHF_WRITE == 0
        return need_address(obj, s, sym, 1) if dyn && !@shared
        return not_pic(obj, s, sym, 1) if @o.textrel == false
        $stderr.puts "nfld: warning: #{obj.name}(#{s.name}): the dynamic linker has to write in this read-only section (DT_TEXTREL)" if @o.textrel == :warn && !@textrel
        @textrel = true
      end
      if dyn
        import(sym)
        @rels << [s, at, @r_word, sym, addend]
      else
        @rels << [s, at, @r_relative, sym, merged?(sym) ? string_addend(sym, addend) : addend]
      end
    end

    # The program uses the address of a shared library's symbol as if it were its own: a function's is then its PLT entry's, for
    # the libraries too, and data is copied into the program.
    def need_address(obj, s, sym, type)
      return not_pic(obj, s, sym, type) if @shared || sym.type == STT_TLS
      if sym.type == 1 || (sym.type == 0 && sym.size > 0)
        copy(obj, sym)
      else
        return if sym.canonical
        need_plt(sym, :addr)
        sym.canonical = true
        # (a slot of its own: looked up for a GOT slot, the name is the PLT entry itself)
        @plt[sym.plt][1] = slots(sym, :jump) if @plt[sym.plt][1] >= 0
      end
    end

    def copy(obj, sym)
      raise Error, "#{obj.name}: the size of #{sym.name} in #{sym.file.name} is not known" if sym.size == 0
      raise Error, "#{obj.name}: #{sym.name} needs a copy relocation (-z nocopyreloc); recompile with -fPIC" if @o.nocopyreloc
      file = sym.file
      value = sym.value
      size = sym.size
      if @copies.nil?
        @copies = Section.new(nil, ".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, 0, 1, 0)
      end
      align = value & -value # (what the library's address shows)
      align = 64 if align > 64 || align == 0
      at = Nfld.align(@copies.size, align)
      @copies.align = align if align > @copies.align
      version = sym.version
      (file.names_at(value) | [sym.name]).each do |name|
        g = global(name)
        next unless g.kind == SHARED && g.file.equal?(file)
        size = g.size if g.size > size
        import(g)
        g.kind = STRONG
        g.copied = true
        g.section = @copies
        g.value = at
      end
      sym.version = version
      @copies.size = at + size
      @rels << [@copies, at, @r_copy, sym, 0]
    end

    # The symbol goes to .dynsym
    def import(sym)
      return if sym.dyn >= 0
      sym.dyn = 0
      @imports << sym
    end

    def slots(sym, *what)
      import(sym) if preemptible?(sym)
      at = @got.size
      what.each { |w| @got << [sym, w] }
      at
    end

    def need_got(sym)
      sym.got = slots(sym, :addr) if sym.got < 0
    end

    def need_gottp(sym)
      return if sym.gottp >= 0
      sym.gottp = slots(sym, :tpoff)
      @static_tls = true if @shared
    end

    def need_gd(sym)
      sym.gd = slots(sym, :module, :dtpoff) if sym.gd < 0
    end

    # what: the GOT slot the entry jumps through, :addr (the symbol's) or :resolver (one of its own). @plt has the slot, or
    # -1 - N for the Nth one of .got.plt, which the dynamic linker fills in at the first call.
    def need_plt(sym, what)
      return if sym.plt >= 0
      if what == :addr && !@o.now && !@riscv && sym.got < 0 && !sym.pcs # (the resolver does not keep a vector function's registers)
        import(sym)
        sym.plt = @plt.size
        @plt << [sym, -1 - @lazies.size]
        @lazies << sym
        return
      end
      need_got(sym) if what == :addr
      slot = what == :addr ? sym.got : slots(sym, what)
      sym.plt = @plt.size
      @plt << [sym, slot]
    end

    # The bytes at -2 and -1 of a load or a call through the GOT that needs no GOT (the address is known and within 2 GiB): what they
    # become. nil: the slot is needed. An undefined weak symbol keeps its slot: its address is 0, which no lea makes.
    def relax_got(data, at, type, sym)
      return nil if !moves?(sym) || preemptible?(sym) # (an absolute value has no place)
      op = data.getbyte(at - 2)
      modrm = data.getbyte(at - 1)
      return [0x8d, modrm] if op == 0x8b                      # mov foo@GOTPCREL(%rip), %r -> lea foo(%rip), %r
      return nil unless type == 41 && op == 0xff
      return [0x67, 0xe8] if modrm == 0x15                    # call *foo@GOTPCREL(%rip) -> addr32 call foo
      return [0xe9, nil] if modrm == 0x25                     # jmp *foo@GOTPCREL(%rip) -> jmp foo; nop
      nil
    end

    # mov or add foo@gottpoff(%rip), %r -> the same with the offset as an immediate: the bytes at -3, -2 and -1
    def relax_gottp(data, at)
      rex = data.getbyte(at - 3)
      op = data.getbyte(at - 2)
      reg = data.getbyte(at - 1) >> 3 & 7
      return nil unless rex == 0x48 || rex == 0x4c
      rex = rex == 0x4c ? 0x49 : 0x48
      return [rex, 0xc7, 0xc0 | reg] if op == 0x8b
      return [rex, 0x81, 0xc0 | reg] if op == 0x03
      nil
    end

    LINKER_SYMBOLS = %w[__ehdr_start __executable_start __rela_iplt_start __rela_iplt_end __preinit_array_start __preinit_array_end
                        __init_array_start __init_array_end __fini_array_start __fini_array_end _GLOBAL_OFFSET_TABLE_ __bss_start
                        _edata edata _end end _etext etext __etext __GNU_EH_FRAME_HDR _DYNAMIC
                        _TLS_MODULE_BASE_].to_h { |n| [n, true] }.freeze
    LINKER_SYMBOL_BYTES = LINKER_SYMBOLS.keys.map(&:bytesize).max # (of the longest)

    def linker_symbol?(sym)
      return false if sym.name.nil? || (@o.magic && sym.name == "__ehdr_start")
      return sym.name != "_DYNAMIC" || @dynamic if LINKER_SYMBOLS.key?(sym.name)
      return @riscv if sym.name == "__global_pointer$"
      name = boundary(sym.name)
      !name.nil? && @by_name.key?(name)
    end

    def boundary(name)
      return name[8..] if name.start_with?("__start_")
      name.start_with?("__stop_") ? name[7..] : nil
    end

    # ---- the linker's own sections

    def own(name, type, flags, size, align, data = nil)
      s = Section.new(nil, name, type, flags, size, align, 0)
      s.data = data
      add_input(s)
      s
    end

    def synthesize
      add_input(@copies) unless @copies.nil?
      own_build_id unless @o.build_id.nil?
      own_package_note unless @o.package_metadata.nil?
      note = property_note
      @property = own(".note.gnu.property", SHT_NOTE, SHF_ALLOC, note.bytesize, 8, note) unless note.nil?
      @got_section = own(".got", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 8 * @got.size, 8) unless @got.empty?
      @plt_head = @lazies.empty? ? 0 : plt_head_size # (what calls the dynamic linker's resolver)
      @plt_section = own(".plt", SHT_PROGBITS, SHF_ALLOC | SHF_EXEC, plt_entry_size * @plt.size + @plt_head, 16) unless @plt.empty?
      @gotplt_section = own(".got.plt", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 8 * @lazies.size + 24, 8) unless @lazies.empty?
      if @dynamic
        dynamic_tables
      else
        n = @got.count { |_, what| what == :resolver }
        if n > 0
          @rela_section = own(irelative_name, SHT_RELA, SHF_ALLOC, 24 * n, 8)
          @rela_section.out.entsize = 24
        end
      end
      return unless @o.eh_hdr && !@eh_sections.empty?
      count = @eh_sections.sum { |s| s.records.count { |r| r.live && !r.cie.nil? } }
      @hdr_section = own(".eh_frame_hdr", SHT_PROGBITS, SHF_ALLOC, 12 + 8 * count, 4)
    end

    # What a static program's IFUNC relocations are called
    def irelative_name = ".rela.plt"

    # .note.gnu.build-id: a hash of the output, put in when it is written (write_file). SHA-256's first bytes, whatever hash
    # --build-id asks for: only its size is what others can tell. With no hash named (and for `fast` and `tree`, which ask
    # for speed) the SHA-256 is of a CRC-32 and an Adler-32 of each slice and not of the slice's bytes, as SHA-256 takes
    # several times as long: an ID that tells one output from another, though not one that nobody can forge.
    BUILD_ID_SIZES = { "plain" => 20, "sha1" => 20, "tree" => 20, "md5" => 16, "uuid" => 16, "fast" => 8, "sha256" => 32 }.freeze

    def own_build_id
      kind = @o.build_id
      size = BUILD_ID_SIZES[kind]
      @build_id_sums = kind == "plain" || kind == "fast" || kind == "tree"
      id = nil
      if kind.start_with?("0x", "0X")
        id = [kind[2..].delete("-:")].pack("H*")
        size = id.bytesize
      elsif kind == "uuid"
        id = Array.new(16) { rand(256) }.pack("C*")
      end
      raise Error, "--build-id=#{kind}: sha1, sha256, md5, uuid, fast, none or 0xHEX" if size.nil? || size == 0
      @build_id = own(".note.gnu.build-id", SHT_NOTE, SHF_ALLOC, 16 + Nfld.align(size, 4), 4,
                      [4, size, 3].pack("V*") + "GNU\0".b + (id || "").b.ljust(Nfld.align(size, 4), "\0".b))
      @build_id_hash = id.nil? ? size : 0
    end

    # --package-metadata: what a distribution says the file is of, as a note
    def own_package_note
      text = @o.package_metadata.b + "\0".b
      own(".note.package", SHT_NOTE, SHF_ALLOC, 16 + Nfld.align(text.bytesize, 4), 4,
          [4, text.bytesize, 0xcafe1a7e].pack("V*") + "FDO\0".b + text.ljust(Nfld.align(text.bytesize, 4), "\0".b))
    end

    # Whether shared libraries see the program's definition: every one of a shared library's, or one that a library uses
    def exported?(s) = visible?(s) && (s.section.nil? || !s.section.out.nil?)

    def visible?(s)
      return false if s.kind < WEAK || s.other == 1 || s.other == 2 || s.linker || (s.name.include?("@") && s.defined_version.nil?)
      @shared || @o.export || s.copied || s.listed || wanted?(s.name)
    end

    def interp? = !@shared && !@o.no_interp && !@o.static

    def dynamic_tables
      if interp?
        interp = @o.interp || machine_interp
        @interp = own(".interp", SHT_PROGBITS, SHF_ALLOC, interp.bytesize + 1, 1, "#{interp}\0")
      end
      @globals.each_value { |s| @exported << s if exported?(s) }
      @exported.each { |s| s.dyn = 0 }
      hashed = @exported + @imports.select { |s| s.kind == SHARED && s.canonical }
      plain = @imports.reject { |s| s.canonical || exported?(s) }
      table = own_hash(plain.size + 1, hashed)
      @dynsyms = plain + table
      @dynsyms.each_with_index { |s, i| s.dyn = i + 1 }

      @dynstr = "\0".b
      @dynstr_at = {}
      @dynsyms.each { |s| dynamic_string(s.plain_name) }
      own_sysv_hash if @o.sysv_hash
      got_relocations
      pack_relative_relocations
      own_versions
      @dynsym_section = own(".dynsym", 11, SHF_ALLOC, 24 * (@dynsyms.size + 1), 8)
      @dynsym_section.out.entsize = 24
      @dynsym_section.out.link = ".dynstr"
      @dynsym_section.out.info = 1
      [".gnu.hash", ".hash"].each { |n| @by_name[n].link = ".dynsym" if @by_name.key?(n) }
      unless @rels.empty?
        @rela_section = own(".rela.dyn", SHT_RELA, SHF_ALLOC, 24 * @rels.size, 8)
        @rela_section.out.entsize = 24
        @rela_section.out.link = ".dynsym"
      end
      unless @lazies.empty?
        @jump_section = own(".rela.plt", SHT_RELA, SHF_ALLOC, 24 * @lazies.size, 8)
        @jump_section.out.entsize = 24
        @jump_section.out.link = ".dynsym"
      end
      dynamic_entries
      own(".dynstr", 3, SHF_ALLOC, @dynstr.bytesize, 1, @dynstr)
    end

    # -z pack-relative-relocs: the relative relocations at even addresses go to .relr.dyn, which keeps an address and then
    # bitmaps of the 63 words after each other; the dynamic linker adds the load address to what is at the place. A C library
    # that does not know the format would leave them unapplied, so one that does not say it does keeps .rela.dyn.
    RELR_VERSION = "GLIBC_ABI_DT_RELR"

    def pack_relative_relocations
      @relr = []
      return unless @o.pack_relative
      return if @libraries.any? { |f| f.soname.start_with?("libc.so.") && !f.defined.include?(RELR_VERSION) }
      @relr, @rels = @rels.partition { |s, off, type, _, _| type == @r_relative && s.align > 1 && off.even? }
      return if @relr.empty?
      @relative_count -= @relr.size
      @relr_section = own(".relr.dyn", SHT_RELR, SHF_ALLOC, 8, 8)
      @relr_section.out.entsize = 8
    end

    # The words of .relr.dyn, as the output section and the offset in it that an address entry names, or the bitmap after one.
    # It depends only on the offsets inside each output section (which is aligned to a word at least when it has one), so it
    # is known before the sections have their addresses.
    def relr_words
      words = []
      @relr.group_by { |s, _| s.out }.each do |out, rows|
        ats = rows.map { |s, off| s.addr + off }.sort
        i = 0
        while i < ats.size
          words << [out, ats[i]]
          base = ats[i] + 8
          i += 1
          loop do
            bits = 0
            while i < ats.size && ats[i] - base < 63 * 8 && (ats[i] - base) % 8 == 0
              bits |= 1 << ((ats[i] - base) / 8 + 1)
              i += 1
            end
            break if bits == 0
            words << [nil, bits | 1]
            base += 63 * 8
          end
        end
      end
      words
    end

    def dynamic_string(text)
      at = @dynstr_at[text]
      return at unless at.nil?
      @dynstr_at[text] = add_string(@dynstr, text)
    end

    # .gnu.hash of the symbols that others look up, from .dynsym's first on: they are given back in the order it needs
    def own_hash(first, syms)
      buckets = syms.size / 4 + 1
      rows = syms.map do |s|
        h = 5381
        s.plain_name.each_byte { |b| h = (h * 33 + b) & 0xffffffff }
        [h, s]
      end
      rows = rows.each_with_index.sort_by { |(h, _), i| (h % buckets) * 0x1000000 + i }.map(&:first)
      words = 1
      words *= 2 while words * 64 < syms.size * 12
      bloom = Array.new(2 * words, 0) # (32 bits each)
      starts = Array.new(buckets, 0)
      chain = []
      rows.each_with_index do |(h, _), i|
        word = h / 64 % words
        [h % 64, (h >> 26) % 64].each { |bit| bloom[2 * word + bit / 32] |= 1 << bit % 32 }
        b = h % buckets
        starts[b] = first + i if starts[b] == 0
        last = i + 1 == rows.size || rows[i + 1][0] % buckets != b
        chain << (last ? h | 1 : h & 0xfffffffe)
      end
      data = [buckets, first, words, 26].pack("V*") + bloom.pack("V*") + starts.pack("V*") + chain.pack("V*")
      own(".gnu.hash", 0x6ffffff6, SHF_ALLOC, data.bytesize, 8, data) if @o.gnu_hash
      rows.map { |_, s| s }
    end

    # The hash of the System V ABI, which .hash and the versions have
    def elf_hash(text)
      h = 0
      text.each_byte do |b|
        h = (h << 4) + b
        high = h & 0xf0000000
        h = (h ^ high >> 24) & 0x0fffffff
      end
      h
    end

    def own_sysv_hash
      buckets = @dynsyms.size / 2 + 1
      starts = Array.new(buckets, 0)
      chain = [0]
      @dynsyms.each_with_index do |s, i|
        b = elf_hash(s.plain_name) % buckets
        chain << starts[b]
        starts[b] = i + 1
      end
      data = ([buckets, chain.size] + starts + chain).pack("V*")
      own(".hash", 5, SHF_ALLOC, data.bytesize, 8, data).out.entsize = 4
    end

    # .gnu.version, .gnu.version_d and .gnu.version_r: the versions of the version script, and of the libraries' symbols
    def own_versions
      defined = @shared && !@o.version_script.nil? ? @o.version_script.versions : []
      number = 1
      own_ids = {}
      defined.each { |name, _| own_ids[name] = number += 1 }
      numbers = @dynsyms.map do |s|
        next s.defined_version.nil? ? 1 : own_ids[s.defined_version] | (s.name.include?("@") ? 0x8000 : 0) if s.version.nil? || s.file.nil?
        ids = s.file.version_ids
        ids[s.version] = number += 1 unless ids.key?(s.version)
        ids[s.version]
      end
      @needed_versions = 0
      @defined_versions = 0
      return if number == 1
      numbers.unshift(0)
      versym = own(".gnu.version", 0x6fffffff, SHF_ALLOC, 2 * numbers.size, 2, numbers.pack("v*"))
      versym.out.entsize = 2
      versym.out.link = ".dynsym"
      own_verdef(defined, own_ids) unless defined.empty?
      files = @libraries.reject { |f| f.version_ids.empty? }
      unless @relr.nil? || @relr.empty?
        files.each { |f| f.version_ids[RELR_VERSION] = number += 1 if f.soname.start_with?("libc.so.") }
      end
      @needed_versions = files.size
      return if files.empty?
      data = "".b
      files.each_with_index do |f, i|
        ids = f.version_ids
        data << [1, ids.size, dynamic_string(f.soname), 16, i + 1 == files.size ? 0 : 16 + 16 * ids.size].pack("vvVVV")
        left = ids.size
        ids.each do |version, id|
          left -= 1
          data << [elf_hash(version), 0, id, dynamic_string(version), left == 0 ? 0 : 16].pack("VvvVV")
        end
      end
      need = own(".gnu.version_r", 0x6ffffffe, SHF_ALLOC, data.bytesize, 8, data)
      need.out.link = ".dynstr"
      need.out.info = files.size
    end

    # The first record names the library itself.
    def own_verdef(defined, ids)
      rows = [[@o.soname || File.basename(@o.out), []]] + defined
      data = "".b
      rows.each_with_index do |(name, after), i|
        names = [name] + after
        after.each { |n| raise Error, "version #{name} follows #{n}, which the --version-script has not" unless ids.key?(n) }
        data << [1, i == 0 ? 1 : 0, i + 1, names.size, elf_hash(name), 20, i + 1 == rows.size ? 0 : 20 + 8 * names.size].pack("vvvvVVV")
        names.each_with_index { |n, k| data << [dynamic_string(n), k + 1 == names.size ? 0 : 8].pack("VV") }
      end
      @defined_versions = rows.size
      s = own(".gnu.version_d", 0x6ffffffd, SHF_ALLOC, data.bytesize, 8, data)
      s.out.link = ".dynstr"
      s.out.info = rows.size
    end

    def got_relocations
      @got.each_with_index do |(sym, what), i|
        dyn = !sym.nil? && preemptible?(sym)
        type, addend =
          case what
          when :addr then dyn ? [@r_glob, 0] : @pic && moves?(sym) ? [@r_relative, 0] : nil
          when :jump then [@r_jump, 0]
          when :tpoff then dyn || @shared ? [@r_tpoff, 0] : nil
          when :module then dyn || @shared ? [@r_module, 0] : nil # (a program is module 1)
          when :desc then [@r_desc, 0]
          when :dtpoff then dyn ? [@r_dtpoff, 0] : nil
          when :resolver then [@r_irelative, 0]
          end
        next if type.nil?
        named = dyn || type == @r_relative || type == @r_tpoff || type == @r_desc || type == @r_irelative
        @rels << [@got_section, 8 * i, type, named ? sym : nil, addend]
      end
      # the relative ones first (DT_RELACOUNT), an IFUNC's last: its resolver may use what the others fill in
      relative = @rels.select { |r| r[2] == @r_relative }
      last = @rels.select { |r| r[2] == @r_irelative }
      @relative_count = relative.size
      @rels = relative + @rels.reject { |r| r[2] == @r_relative || r[2] == @r_irelative } + last
    end

    # .dynamic: rows of a tag, what its value is and of what: a number, a section's address or size, a symbol's address
    def dynamic_entries
      rows = @libraries.map { |f| [1, :number, dynamic_string(f.soname)] }
      rows << [14, :number, dynamic_string(@o.soname)] unless @o.soname.nil?
      @o.auxiliaries.each { |name| rows << [0x7ffffffd, :number, dynamic_string(name)] }
      rows << [0x7fffffff, :number, dynamic_string(@o.filter)] unless @o.filter.nil?
      rows << [0x6ffffefc, :number, dynamic_string(@o.audits.join(":"))] unless @o.audits.empty?
      rows << [0x6ffffefb, :number, dynamic_string(@o.depaudits.join(":"))] unless @o.depaudits.empty?
      rows << [@o.old_rpath ? 15 : 29, :number, dynamic_string(@o.runpaths.uniq.join(":"))] unless @o.runpaths.empty?
      [[@o.init_name, 12], [@o.fini_name, 13]].each do |name, tag|
        s = @globals[name]
        rows << [tag, :symbol, s] if !s.nil? && s.kind >= WEAK
      end
      { ".preinit_array" => [32, 33], ".init_array" => [25, 27], ".fini_array" => [26, 28] }.each do |name, (at, size)|
        rows << [at, :address, name] << [size, :size, name] if @by_name.key?(name)
      end
      rows << [0x6ffffef5, :address, ".gnu.hash"] if @o.gnu_hash
      rows << [4, :address, ".hash"] if @o.sysv_hash
      rows << [5, :address, ".dynstr"] << [6, :address, ".dynsym"]
      rows << [10, :size, ".dynstr"] << [11, :number, 24]
      rows << [21, :number, 0] unless @shared
      unless @rels.empty?
        rows << [7, :address, ".rela.dyn"] << [8, :size, ".rela.dyn"] << [9, :number, 24]
        rows << [0x6ffffff9, :number, @relative_count] if @relative_count > 0
      end
      rows << [36, :address, ".relr.dyn"] << [35, :size, ".relr.dyn"] << [37, :number, 8] unless @relr.empty?
      unless @lazies.empty?
        rows << [3, :address, ".got.plt"] << [2, :size, ".rela.plt"] << [20, :number, 7] << [23, :address, ".rela.plt"]
      end
      machine_entries(rows)
      rows << [22, :number, 0] if @textrel
      rows << [0x6ffffffc, :address, ".gnu.version_d"] << [0x6ffffffd, :number, @defined_versions] if @defined_versions > 0
      rows << [0x6ffffffe, :address, ".gnu.version_r"] << [0x6fffffff, :number, @needed_versions] if @needed_versions > 0
      rows << [0x6ffffff0, :address, ".gnu.version"] if @by_name.key?(".gnu.version")
      now = @o.now ? 1 : 0
      flags = 8 * now | (@static_tls ? 16 : 0) | (@o.symbolic ? 2 : 0) | (@textrel ? 4 : 0) | (@o.flags1 & 0x80 == 0 ? 0 : 1)
      rows << [30, :number, flags] if flags != 0
      flags = now | @o.flags1 | (@o.pie ? 0x08000000 : 0)
      rows << [0x6ffffffb, :number, flags] if flags != 0
      (@o.spare_tags + 1).times { rows << [0, :number, 0] }
      @dynamic_rows = rows
      @dynamic_section = own(".dynamic", 6, SHF_ALLOC | SHF_WRITE, 16 * rows.size, 8)
      @dynamic_section.out.entsize = 16
      @dynamic_section.out.link = ".dynstr"
    end

    # (.dynamic's entries of the machine's own)
    def machine_entries(rows) = nil

    # ---- addresses

    # A segment's kind by rank: read-only, code, data
    def segment(out) = out.rank < 20 ? 0 : out.rank < 30 ? 1 : 2

    def layout
      @outs.reject! { |out| out.inputs.empty? }
      # (sort_by is not stable)
      @outs = @outs.each_with_index.sort_by { |out, i| out.rank * 0x100000 + i }.map(&:first)
      @outs.each_with_index { |out, i| out.index = i + 1 }
      tls = @outs.select { |out| out.flags & SHF_TLS != 0 }
      tls_align = tls.map(&:align).max || 1
      tls.each { |out| out.align = tls_align } # (the segment starts at a multiple of it)
      @outs.each do |out|
        at = 0
        out.inputs.each do |s|
          at = Nfld.align(at, s.align)
          s.addr = at
          at += s.size
        end
        out.size = at
      end
      unless @relr_section.nil?
        @relr_words = relr_words
        @relr_section.size = @relr_section.out.size = 8 * @relr_words.size
      end
      loaded = @outs.select { |out| out.flags & SHF_ALLOC != 0 }
      @segments = []
      starts = @o.starts.select { |name, _| loaded.any? { |out| out.name == name } }
      @loads_max = (@o.magic ? 1 : 3) + starts.size
      loaded.each { |out| out.align = @o.section_align[out.name] if (@o.section_align[out.name] || 0) > out.align }
      phnum = @loads_max + @o.spare_headers + 1 + (tls.empty? ? 0 : 1) + 1 + (@hdr_section.nil? ? 0 : 1) + loaded.count { |out| out.type == SHT_NOTE } +
              (@interp.nil? ? 0 : 2) + (@dynamic ? 1 : 0) + (@property.nil? ? 0 : 1)
      pos = 64 + 56 * phnum
      addr = @base + pos
      @segments << [4, 0, @base, pos, pos] # flags, file position, address, bytes in the file, bytes in memory
      @segments[0] = [7, pos, addr, 0, 0] if @o.magic # (-n, -N: one of all, and the headers are not loaded)
      kind = 0
      relro = false
      relro_start = nil
      relro_end = nil
      loaded.each do |out|
        if !@o.magic && (segment(out) != kind || (relro && !relro?(out)))
          if segment(out) == kind # (the end of what is read-only after the start: a page's)
            relro_end = Nfld.align(addr, PAGE)
            pos += relro_end - addr
            addr = relro_end
          else
            kind = segment(out)
            pos = Nfld.align(pos, PAGE)
            addr = Nfld.align(addr, @page) + pos % @page
            @segments << [[4, 5, 6][kind], pos, addr, 0, 0]
          end
          relro = false
        end
        fixed = starts[out.name]
        unless fixed.nil?
          if (fixed < addr && !@o.magic) || fixed % out.align != 0 || relro?(out) || out.flags & SHF_TLS != 0
            raise Unsupported, "section #{out.name} at 0x#{fixed.to_s(16)}: not supported there"
          end
          old = @segments.last
          old[4] = relro_end - old[2] if relro_end && relro_end - old[2] > old[4]
          pos += (fixed - pos) % @page
          addr = fixed
          @segments.pop if (@segments.size > 1 || @o.magic) && old[4] == 0
          @segments << [@o.magic ? 7 : [4, 5, 6][kind], pos, addr, 0, 0]
        end
        start = Nfld.align(addr, out.align)
        pos += start - addr
        out.addr = start
        out.pos = pos
        relro = true if relro?(out)
        relro_start = start if relro && relro_start.nil?
        if out.type == SHT_NOBITS && out.flags & SHF_TLS != 0 # (.tbss takes no room: each thread's copy has it)
          addr = start
          next
        end
        addr = start + out.size
        pos += out.size unless out.type == SHT_NOBITS
        seg = @segments.last
        seg[3] = pos - seg[1] unless out.type == SHT_NOBITS
        seg[4] = addr - seg[2]
      end
      relro_end = Nfld.align(addr, PAGE) if relro
      if relro_end # (the segment reaches the end of its RELRO part)
        seg = @segments.last
        seg[4] = relro_end - seg[2] if seg[2] <= relro_start && relro_end - seg[2] > seg[4]
      end
      @end = addr
      order_magic(loaded) if @o.magic
      @relro = relro_start.nil? ? nil : [relro_start, relro_end]
      @phnum = phnum
      @tls = tls.empty? ? nil : tls
      unless tls.empty?
        @tls_start = tls[0].addr
        @tls_size = tls.last.addr + tls.last.size - @tls_start
        @tls_align = tls_align
        @tls_end = Nfld.align(@tls_start + @tls_size, tls_align)
      end
      @outs.each do |out|
        if out.flags & SHF_ALLOC == 0
          pos = Nfld.align(pos, out.align)
          out.pos = pos
          pos += out.size
        end
        out.inputs.each do |s|
          s.addr += out.addr
          s.sources&.each { |from| from.addr = s.addr }
        end
      end
      @file_end = pos
      if @rv32 # (its addresses are all 32 bits reach, and wrap)
        raise Unsupported, "rv32: the program ends above 4 GiB" if @end > 0xffffffff
      elsif @end >= 0x7fffffff
        raise Unsupported, "the program is larger than 2 GiB"
      end
    end

    def define_linker_symbols
      find = ->(name) { @by_name[name] if !@by_name[name].nil? && !@by_name[name].inputs.empty? }
      set = lambda do |name, addr|
        s = @globals[name]
        next if s.nil? || s.kind >= WEAK
        s.kind = STRONG
        s.linker = true
        s.value = addr
      end
      set.("__ehdr_start", @base) unless @o.magic
      if @riscv # (what gp is set to: nothing nfld writes is relative to it)
        set.("__global_pointer$", riscv_small_data + 0x800)
      end
      set.("__executable_start", @base)
      { "__rela_iplt" => ".rela.plt", "__preinit_array" => ".preinit_array", "__init_array" => ".init_array",
        "__fini_array" => ".fini_array" }.each do |sym, name|
        out = find.(name)
        out = nil if @dynamic && sym == "__rela_iplt" # (the dynamic linker applies them)
        set.("#{sym}_start", out.nil? ? @base : out.addr)
        set.("#{sym}_end", out.nil? ? @base : out.addr + out.size)
      end
      got = find.(".got")
      @got_base = got.nil? ? @end : got.addr
      set.("_GLOBAL_OFFSET_TABLE_", @got_base)
      bss = @outs.find { |out| out.rank >= 50 && out.rank < 90 }
      data_end = bss.nil? ? @end : bss.addr
      %w[__bss_start _edata edata].each { |n| set.(n, data_end) }
      %w[_end end].each { |n| set.(n, @end) }
      code = @outs.select { |out| out.flags & SHF_EXEC != 0 }.last
      %w[_etext etext __etext].each { |n| set.(n, code.nil? ? @base : code.addr + code.size) }
      set.("__GNU_EH_FRAME_HDR", @hdr_section.nil? ? 0 : @hdr_section.addr)
      @globals.each_value do |s|
        next if s.kind >= WEAK
        name = boundary(s.name)
        out = name.nil? ? nil : find.(name)
        next if out.nil?
        set.(s.name, s.name.start_with?("__start_") ? out.addr : out.addr + out.size)
        s.other = @o.start_stop_visibility unless @o.start_stop_visibility == 0
      end
      set.("_DYNAMIC", @dynamic_section.addr) if @dynamic
      @thread_pointer = thread_pointer
      set.("_TLS_MODULE_BASE_", tls_module_base)
      start = @globals[@o.entry]
      error("undefined symbol #{@o.entry}: the program has no entry") if !@shared && start.kind < WEAK
      @globals.each_value do |s| # (-u: a name no relocation uses may stay undefined)
        error("undefined symbol #{s.name} (-u)") if s.kind < SHARED && !@shared && @o.undefined.include?(s.name)
      end
      @o.required.each { |name| error("required symbol #{name} is not defined") if global(name).kind < WEAK }
    end

    # A symbol's address. An IFUNC's is its PLT entry, the one address the program has for it, and so is that of a shared library's
    # function when the program needs one (need_address).
    def address(sym)
      return plt_address(sym) if sym.canonical
      return 0 if sym.kind < WEAK
      sym.section.nil? ? sym.value : sym.section.addr + sym.value
    end

    def plt_address(sym) = @plt_section.addr + @plt_head + plt_entry_size * sym.plt

    # What a call goes to
    def target(sym) = sym.plt >= 0 ? plt_address(sym) : address(sym)

    # ---- the output

    # The output is written in slices, runs of the inputs' sections, each into its own place of the file, by this process and by
    # others that it forks (they have everything this one knows). What nfld itself makes is this process's to write. The
    # slices do not depend on the number of processes, as the build ID is a hash of theirs.
    def write
      File.delete(@o.out) if File.file?(@o.out) # (/dev/null stays)
      File.binwrite(@o.out, "")
      write_file
      if @o.compress_debug && !compress_debug # (a section that does not get smaller stays as it is: written whole, then)
        @unstreamed = true
        File.binwrite(@o.out, "")
        write_file
        compress_debug
      end
      flatten_output if @o.binary
      File.chmod(0o755, @o.out) if File.file?(@o.out)
    rescue Error, SystemCallError
      File.delete(@o.out) if File.file?(@o.out)
      raise
    end

    def write_file
      list = slices(true)
      @mapped = map_output(list)
      digests = write_with_others(list)
      if digests.nil? # (one process: also when another failed, for its errors)
        begin
          digests = write_slices(list)
        rescue Unsorted
          list = slices(false)
          digests = write_slices(list)
        end
        check
      end
      unless @mapped.nil? # (the mapping ends with a page, which may be after the file's end)
        @mapped = nil
        raise Error, "#{@o.out}: cannot be cut to its length" if NfldCodec.out_cut(@o.out, @file_size).nil?
      end
      id = build_id_hash? ? Digest::SHA256.digest(digests.join) : nil
      File.binwrite(@o.out, id.byteslice(0, @build_id_hash), file_pos(@build_id) + 16) unless id.nil?
    end

    def build_id_hash? = !@build_id.nil? && @build_id_hash > 0

    # The output file as a String that is the file mapped for writing (NfldCodec.out_map, the compiled linker's): a slice's
    # sections are copied and relocated there, in whichever process takes it, in place of a String of the slice that is then
    # written. nil where that is not to be: CRuby, a machine whose relocation moves bytes, a file that is written twice
    # (compressed debug sections) or made flat, and --no-mmap-output-file.
    def map_output(list)
      return nil if !words_in_place? || @machine != X86_64 || @o.compress_debug || @o.binary || @o.no_map_output
      stop = 0
      list.each do |slice|
        return nil unless slice.room.nil?
        next unless slice.data.nil?
        slice.parts.each do |s, low, high, _from, _to|
          to = file_pos(s) + (s.records.nil? && s.packed == 0 ? high : low + s.size)
          stop = to if to > stop
        end
      end
      stop == 0 ? nil : NfldCodec.out_map(@o.out, stop)
    end

    # What the build ID has of a part of the output
    def digest(bytes)
      return "" unless build_id_hash?
      return Digest::SHA256.digest(bytes) unless @build_id_sums
      NfldCodec.sums(bytes, 0, bytes.bytesize, "").b + [bytes.bytesize].pack("Q<") # (the compiled call's String is not binary)
    end

    # parts: [section, its bytes from, to, its relocations from, to (bytes of its table)]
    class Slice
      attr_reader :pos, :parts
      attr_accessor :cost, :digest
      # A slice of a section that is compressed as it is made has, in place of being written: lead and room, the zeros before
      # it and the bytes it stands for in the section; chunks, [checksum, compressed bytes, length] of each. data: the bytes of
      # one that is nfld's own (merged strings).
      attr_accessor :lead, :room, :chunks, :data
      def initialize(pos)
        @pos = pos
        @parts = []
        @cost = 0
      end
    end

    # A section whose relocations are not in the order of their places cannot be split.
    class Unsorted < StandardError
    end

    SLICE = 8 << 20 # about what a slice costs, in bytes copied
    STREAM_SLICE = 2 << 20 # of a compressed one, whose bytes cost more: the processes end closer together
    STREAM_LEAST = 1 << 16 # smaller debug sections are written, then compressed
    STREAM_COST = 4 # (compressing is the longer part: for the order in which slices are taken)

    # Whether a section is compressed where it is made, its bytes never written as they are
    def streamed?(o)
      return false if !@o.compress_debug || @unstreamed || o.flags & SHF_ALLOC != 0 || o.type == SHT_NOBITS
      o.name.start_with?(".debug_") && o.size >= STREAM_LEAST && o.inputs.all? { |s| !s.obj.nil? || !s.sources.nil? || s.size == 0 }
    end
    RELOCATION_COST = 60 # (as many bytes)
    # RISC-V's are applied one by one from an Array of the table's words (relocate_piece), not read in place: a program of
    # 2.5 MB with 12 MB of them was written by two processes in 70 ms, and is by four in 45.
    RISCV_RELOCATION_COST = 240

    def cost(bytes, relocations) = bytes + relocations / 24 * (@riscv ? RISCV_RELOCATION_COST : RELOCATION_COST)

    def slices(split)
      all = []
      @streamed = {} # section -> its slices in the order of their places
      @outs.each do |o|
        next if o.type == SHT_NOBITS
        last = nil
        stream = streamed?(o)
        limit = stream ? STREAM_SLICE : SLICE
        first = all.size
        o.inputs.each do |s|
          if s.obj.nil? # (nfld's own: a slice does not go over it)
            last = nil
            next
          end
          next if s.type == SHT_NOBITS || s.size == 0
          parts_of(s, split, limit).each do |part|
            more = cost(part[2] - part[1], part[4] - part[3])
            if last.nil? || last.cost + more > limit
              last = Slice.new(file_pos(s) + part[1])
              all << last
            end
            last.parts << part
            last.cost += more
          end
        end
        lay_out(o, all, first) if stream
      end
      all
    end

    # The slices of a streamed section, all[first..] and those of nfld's own bytes in it: what each stands for
    def lay_out(o, all, first)
      o.inputs.each do |s|
        next if s.sources.nil?
        at = 0
        while at < s.data.bytesize
          piece = Slice.new(file_pos(s) + at)
          piece.data = s.data.byteslice(at, STREAM_SLICE)
          piece.cost = piece.data.bytesize
          all << piece
          at += STREAM_SLICE
        end
      end
      mine = all[first..].sort_by(&:pos)
      mine.each_with_index do |slice, k|
        slice.lead = k == 0 ? slice.pos - o.pos : 0
        slice.room = (k + 1 < mine.size ? mine[k + 1].pos : o.pos + o.size) - slice.pos + slice.lead
        slice.cost *= STREAM_COST
      end
      @streamed[o] = mine
    end

    # Debug information of one file can be most of the output: it is cut between two relocations.
    def parts_of(s, split, limit)
      table = s.rela.nil? ? 0 : s.rela[1]
      count = cost(s.size, table) / limit + 1
      return [[s, 0, s.size, 0, table]] if !split || count == 1 || s.flags & SHF_ALLOC != 0 || s.packed != 0 || !s.records.nil?
      parts = []
      low = 0
      from = 0
      n = table / 24
      (1...count).each do |k|
        to = n * k / count
        if n == 0
          high = s.size * k / count
        else
          next if 24 * to <= from
          high = place_of(s, to)
          next if high < low || high > s.size || high - place_of(s, to - 1) < 8 # (no room for the widest one)
        end
        parts << [s, low, high, from, 24 * to]
        low = high
        from = 24 * to
      end
      parts << [s, low, s.size, from, table]
    end

    def place_of(s, i) = s.obj.data.byteslice(s.rela[0] + 24 * i, 8).unpack("q<")[0]

    # Writes the slices; their digests, and that of nfld's own parts last
    def write_slices(list)
      own = write_rest
      list.map { |slice| write_slice(slice) } << own
    end

    # Writes or compresses a slice; the digest of its bytes (none for nfld's own, which write_rest counts)
    def write_slice(slice)
      return write_mapped(slice) if !@mapped.nil? && slice.data.nil?
      out = slice.data.nil? ? slice_bytes(slice) : slice.data
      if slice.room.nil?
        File.binwrite(@o.out, out, slice.pos)
      else
        slice.chunks = chunks_of(slice, out)
      end
      slice.data.nil? ? digest(out) : ""
    end

    # slice_bytes into the mapped output: the file is new, so what no section has is zeros already. A slice is some megabytes
    # and is gone over three times (copied, relocated, summed for the build ID), so it is done a run of sections at a time
    # (RUN): the later passes then find the bytes in the processor's cache, and the sums go on from one run to the next.
    # A section that was cut (parts_of) is in one run with its other parts, as in_order has it.
    def write_mapped(slice)
      out = @mapped
      parts = slice.parts
      sums = build_id_hash? && @build_id_sums ? "" : nil
      summed = slice.pos
      stop = slice.pos
      first = 0
      while first < parts.size
        after = first
        size = 0
        while after < parts.size && (size < RUN || parts[after][0].equal?(parts[after - 1][0]))
          s, low, high, = parts[after]
          at = file_pos(s) + low
          if !s.records.nil?
            stop = at + s.size
          elsif s.packed == 0
            NfldCodec.out_copy(out, at, s.obj.data, s.pos + low, high - low)
            stop = at + high - low
          else
            piece = s.obj.bytes(s)
            NfldCodec.out_copy(out, at, piece, 0, piece.bytesize)
            stop = at + piece.bytesize
          end
          size += high - low
          after += 1
        end
        while first < after
          s, low, _high, from, to = parts[first]
          first += 1
          at = file_pos(s) + low
          if !s.records.nil?
            write_eh_frame(out, at, s)
            next
          end
          relocate(out, at - low, s, from, to) if to > from
          patch(out, at, s) unless @patches.empty?
        end
        next if sums.nil? || stop <= summed
        sums = NfldCodec.sums(out, summed, stop, sums)
        summed = stop
      end
      return "" unless build_id_hash?
      return digest(out.byteslice(slice.pos, stop - slice.pos)) if sums.nil?
      sums = NfldCodec.sums(out, slice.pos, slice.pos, "") if sums.empty? # (no bytes)
      sums.b + [stop - slice.pos].pack("Q<") # (the compiled call's String is not binary)
    end

    RUN = 256 << 10 # bytes of sections that are copied before they are relocated and summed

    # The slice's bytes: its sections' are joined into one String of the size that they need (one that grows as they are added
    # is moved, and has room for twice as much at the end), and then relocated there.
    def slice_bytes(slice)
      pieces = []
      size = 0
      slice.parts.each do |s, low, high, _from, _to|
        at = file_pos(s) + low - slice.pos
        if at > size
          pieces << "\0".b * (at - size)
          size = at
        end
        piece = !s.records.nil? ? "\0".b * s.size : s.packed == 0 ? s.obj.data.byteslice(s.pos + low, high - low) : s.obj.bytes(s)
        pieces << piece
        size += piece.bytesize
      end
      out = pieces.join
      slice.parts.each do |s, low, _high, from, to|
        at = file_pos(s) + low - slice.pos
        if !s.records.nil?
          write_eh_frame(out, at, s)
          next
        end
        relocate(out, at - low, s, from, to) if to > from
        patch(out, at, s) unless @patches.empty?
      end
      out
    end

    # (instructions that are moved: AArch64's)
    def patch(out, at, s) = nil

    # What no input has, each at its place: the headers, nfld's sections, and what follows the last section
    def write_rest
      places = [[0, 64 + 56 * @phnum]]
      @outs.each do |o|
        next if o.type == SHT_NOBITS
        o.inputs.each { |s| places << [file_pos(s), s.size] if s.obj.nil? && s.size > 0 && s.sources.nil? }
      end
      out = "\0".b * places.map(&:sum).max
      write_own(out)
      tail = "".b
      write_headers(out, tail)
      text = "".b
      places.each do |pos, size|
        part = out.byteslice(pos, size)
        File.binwrite(@o.out, part, pos)
        text << part if build_id_hash?
      end
      @outs.each do |o|
        stream = streamed?(o)
        o.inputs.each do |s|
          next if s.sources.nil?
          File.binwrite(@o.out, s.data, file_pos(s)) unless stream
          text << s.data if build_id_hash?
        end
      end
      File.binwrite(@o.out, tail, @file_end)
      @file_size = @file_end + tail.bytesize
      digest(text << tail)
    end

    # The same by several processes; nil when there is work for one only, or when one failed. Each takes the number of the
    # next slice from a pipe, the costly ones first, until it is empty: a read of a pipe takes its bytes at once.
    def write_with_others(list)
      jobs = [@o.jobs || Nfld.processors, list.sum(&:cost) / SLICE + 1, list.size + 1].min
      return nil if jobs < 2 || list.size > MOST_SLICES
      order = (0...list.size).sort_by { |i| [-list[i].cost, i] }
      # several slices to a number, when there are more than the queue holds
      step = (order.size + MOST_NUMBERS - 1) / MOST_NUMBERS
      queue, numbers = IO.pipe
      numbers.write((0...((order.size + step - 1) / step)).to_a.pack("V*"))
      numbers.close
      others = []
      (jobs - 1).times do
        other = write_elsewhere(list, order, step, queue)
        break if other.nil? # (no more processes)
        others << other
      end
      digests = Array.new(list.size + 1)
      failed = false
      begin
        digests[list.size] = write_rest
        take_slices(list, order, step, queue) { |i, digest| digests[i] = digest }
      rescue Error, Unsorted, SystemCallError
        failed = true
      end
      queue.close
      others.each do |pid, pipe|
        text = pipe.read.b
        pipe.close
        Process.wait(pid)
        failed = true unless $?.success?
        read_results(text, list, digests)
      end
      return digests if !failed && @errors.empty? && digests.none?(&:nil?)
      @errors.clear
      nil
    end

    MOST_SLICES = 1 << 13
    # The numbers of the queue are all in its pipe before anything reads them: 4 KiB, which a pipe of one page holds. Linux
    # gives a user who has many pipes open pipes of one or two pages (pipe-user-pages-soft), not the 64 KiB of the others,
    # and a write of more than a pipe holds waits for a reader.
    MOST_NUMBERS = 1 << 10

    # What another process says of each slice it took: number, the digest, and the compressed chunks
    def result(i, slice, digest)
      chunks = slice.chunks || []
      text = [i, digest.bytesize, chunks.size].pack("VVV") << digest
      chunks.each { |sum, bytes, length| text << [sum, bytes.bytesize, length].pack("VVV") << bytes }
      text
    end

    def read_results(text, list, digests)
      at = 0
      while at + 12 <= text.bytesize
        i, size, count = text.byteslice(at, 12).unpack("VVV")
        digests[i] = text.byteslice(at + 12, size)
        at += 12 + size
        next if count == 0
        chunks = []
        count.times do
          sum, bytes, length = text.byteslice(at, 12).unpack("VVV")
          chunks << [sum, text.byteslice(at + 12, bytes), length]
          at += 12 + bytes
        end
        list[i].chunks = chunks
      end
    end

    def take_slices(list, order, step, queue)
      loop do
        first = queue.readpartial(4).unpack("V")[0] * step
        at = first
        while at < first + step && at < order.size
          i = order[at]
          yield i, write_slice(list[i])
          at += 1
        end
      end
    rescue EOFError
      nil
    end

    # A process that takes slices from the queue: its number, and the pipe that gives theirs with the digests
    def write_elsewhere(list, order, step, queue)
      pipe, answer = IO.pipe
      pid = fork do
        done = false
        begin
          text = "".b
          take_slices(list, order, step, queue) { |i, digest| text << result(i, list[i], digest) }
          if @errors.empty?
            answer.write(text)
            done = true
          end
        rescue Error, Unsorted, SystemCallError
          done = false
        end
        exit!(done ? 0 : 1)
      end
      answer.close
      [pid, pipe]
    rescue SystemCallError, NotImplementedError
      nil
    end

    def put32(out, at, v)
      out.bytesplice(at, 4, [v].pack("V")) # (one store when mrbbc compiles it: WORD_STORE)
    end

    def put64(out, at, v)
      out.bytesplice(at, 8, [v].pack("Q<"))
    end

    def put_bytes(out, at, bytes) = bytes.each_with_index { |b, i| out.setbyte(at + i, b) unless b.nil? }

    def fits(v, low, high, obj, s, sym, type)
      return if v >= low && v <= high
      return if @rv32 && high >= 0x7ffff000 # (rv32's addresses wrap: a lui or auipc and its addi reach them all)
      error("#{obj.name}(#{s.name}): relocation #{type} against #{sym.name || "a local symbol"} does not fit (0x#{v.to_s(16)})")
    end

    RELOCATIONS_AT_ONCE = 512 # (a table can be 40 MB: its words stay in the processor's cache)

    # Applies s's relocations from ... to (bytes of its table) to its copy, whose start is or would be out[base]
    def relocate(out, base, s, from, to)
      return relocate_words(out, base, s, from, to) if words_in_place?
      return riscv_relocate_words(out, base, s, from, to) if IN_PLACE && @riscv
      data = s.obj.data
      at = s.rela[0] + from
      stop = s.rela[0] + to
      whole = to - from == s.rela[1]
      last = 0
      skip = 0 # (relocations of the next piece that the last one of this has done)
      while at < stop
        size = 24 * RELOCATIONS_AT_ONCE
        size = stop - at if size > stop - at
        rels = data.byteslice(at, size).unpack("q<*")
        last = in_order(rels, last) unless whole
        skip = relocate_piece(out, base, s, rels, skip)
        at += size
      end
    end

    # The last of the places, which are to be in order: one before another part's bytes would be written into them
    def in_order(rels, last)
      i = 0
      n = rels.size
      while i < n
        off = rels[i]
        raise Unsorted if off < last
        last = off
        i += 3
      end
      last
    end

    def relocate_piece(out, base, s, rels, skip) = riscv_relocate(out, base, s, rels, skip)

    def words_in_place? = !@riscv

    # Compiled by mrbbc, a word of a table is read in place (WORD_LOAD), so no Array of them is made; in CRuby an Array of a
    # piece's words is quicker than three calls a relocation.
    IN_PLACE = !defined?(RubyVM)

    # relocate for x86-64, which reads the table itself (at: the relocation's place in the file). The places of a part of a
    # table are to be in order (in_order).
    def relocate_words(out, base, s, from, to)
      data = s.obj.data
      at = s.rela[0] + from
      stop = s.rela[0] + to
      sorted = to - from != s.rela[1]
      last = 0
      direct = IN_PLACE
      rels = nil
      first = at # (rels are the words of first ... upto)
      upto = at
      obj = s.obj
      alloc = s.flags & SHF_ALLOC != 0
      addresses = alloc ? obj.addresses : obj.debug_addresses
      dropped = alloc ? 0 : dropped_value(s)
      delta = base - s.addr
      strings = nil # the merged section that the last 32-bit relocation against one was about: how it is written there,
      strings_info = -1
      strings_addr = 0
      wait = 0 # how many relocations go by before the plain ones are asked for again (NfldCodec.relocs)
      asked = 1
      while at < stop
        if direct
          if wait == 0
            # the plain ones from here on, in one call: all of what debug information has but a symbol's first
            got = NfldCodec.relocs(out, base, data, at, stop, addresses, dropped, sorted ? 1 : 0, last, strings_info, strings_addr,
                                   strings.nil? ? nil : strings.table, strings.nil? ? nil : strings.news)
            if got > at
              last = data.byteslice(got - 24, 8).unpack1("q<") if sorted
              at = got
              asked = 1
              next
            end
            # (none: a section of code has few, so it is asked less and less often)
            asked = asked < 64 ? asked * 2 : 64
            wait = asked
          end
          wait -= 1
          off, info, addend = data.byteslice(at, 24).unpack("q<q<q<")
        else
          if at >= upto
            first = at
            upto = at + 24 * RELOCATIONS_AT_ONCE
            upto = stop if upto > stop
            rels = data.byteslice(first, upto - first).unpack("q<*")
          end
          k = (at - first) >> 3
          off = rels[k]
          info = rels[k + 1]
          addend = rels[k + 2]
        end
        if sorted
          raise Unsorted if off < last
          last = off
        end
        if info == strings_info && !strings.nil?
          put32(out, base + off, strings.merged_at(addend) + strings_addr)
          at += 24
          next
        end
        type = info & 0xffffffff
        if type == 1 || type == 10 # (R_X86_64_64 and 32: nearly all of what debug information has)
          v = addresses[info >> 32]
          unless v.nil?
            # (debug information about a function that went with its group: a C++ program's has more of these than of any other)
            v = v == DROPPED ? dropped : v + addend
            if type == 1
              put64(out, base + off, v)
            else
              fits(v, 0, 0xffffffff, obj, s, obj.symbol(info >> 32), type) if v < 0 || v > 0xffffffff
              put32(out, base + off, v)
            end
            at += 24
            next
          end
          if !alloc && obj.dropped?(info >> 32) # (as below, with no Symbol_ made for it: each process would make its own)
            addresses[info >> 32] = DROPPED
            next
          end
        end
        sym = obj.symbol(info >> 32)
        place = s.addr + off
        if merged?(sym)
          addend = string_addend(sym, addend)
          if type == 1 || type == 10 # (each has its own string: no address to keep)
            v = address(sym) + addend
            fits(v, 0, 0xffffffff, obj, s, sym, type) if type == 10
            type == 1 ? put64(out, base + off, v) : put32(out, base + off, v)
            if type == 10 && sym.value == 0 && address(sym) + sym.section.out.size <= 0xffffffff
              strings = sym.section.strings
              strings_info = info
              strings_addr = address(sym)
            end
            at += 24
            next
          end
        end
        if type == 2 || type == 4
          to = sym.section
          v = (to.nil? || sym.plt >= 0 || sym.kind < WEAK ? (type == 4 ? target(sym) : address(sym)) : to.addr + sym.value) + addend - place
          fits(v, -0x80000000, 0x7fffffff, obj, s, sym, type) if v < -0x80000000 || v > 0x7fffffff
          put32(out, place + delta, v)
        elsif !alloc && sym.kind < WEAK && !sym.canonical
          if type == 1 || type == 10
            addresses[info >> 32] = DROPPED
            next # (now as a dropped one)
          end
          put32(out, base + off, dropped) unless type == 0
        elsif type == 1 || type == 10
          addresses[info >> 32] = address(sym)
          next # (now with the address)
        elsif type != 0
          at += 24 * apply(out, place + delta, place, type, sym, addend, s, alloc)
        end
        at += 24
      end
    end

    DROPPED = -(1 << 61) # (no address)

    # What debug information about a dropped function has for its address: 0, and 1 in the lists that end at two zeros
    def dropped_value(s) = s.name == ".debug_ranges" || s.name == ".debug_loc" ? 1 : 0

    def tpoff(sym) = sym.kind < WEAK ? 0 : address(sym) - @thread_pointer

    # One of the rarer relocations, for the word at out[at]; gives how many relocations after it were part of the same sequence.
    def apply(out, at, place, type, sym, addend, s, alloc)
      obj = s.obj
      case type
      when 11 # 32S
        v = address(sym) + addend
        fits(v, -0x80000000, 0x7fffffff, obj, s, sym, type)
        put32(out, at, v)
      when 12, 13 # 16, PC16
        v = address(sym) + addend - (type == 13 ? place : 0)
        fits(v, -0x8000, 0xffff, obj, s, sym, type)
        put_bytes(out, at, [v & 255, v >> 8 & 255])
      when 14, 15 # 8, PC8
        v = address(sym) + addend - (type == 15 ? place : 0)
        fits(v, -0x80, 0xff, obj, s, sym, type)
        out.setbyte(at, v & 255)
      when 24 then put64(out, at, address(sym) + addend - place) # PC64
      when 25 then put64(out, at, address(sym) + addend - @got_base) # GOTOFF64
      when 26 then put32(out, at, @got_base + addend - place) # GOTPC32
      when 32 then put32(out, at, sym.size + addend) # SIZE32
      when 33 then put64(out, at, sym.size + addend) # SIZE64
      when 9 then put32(out, at, got_slot(sym.got) + addend - place) # GOTPCREL
      when 41, 42 # GOTPCRELX, REX_GOTPCRELX
        op = sym.got >= 0 && relax_got(out, at, type, sym).nil? ? nil : relax_got(out, at, type, sym)
        if op.nil?
          put32(out, at, got_slot(sym.got) + addend - place)
        elsif op[0] == 0xe9 # (one byte shorter: the jump starts where the old one did)
          out.setbyte(at - 2, 0xe9)
          put32(out, at - 1, address(sym) + addend - place + 1)
          out.setbyte(at + 3, 0x90)
        else
          put_bytes(out, at - 2, op)
          v = address(sym) + addend - place
          fits(v, -0x80000000, 0x7fffffff, obj, s, sym, type)
          put32(out, at, v)
        end
      when 17 then put64(out, at, address(sym) + addend - @tls_start) # DTPOFF64
      when 18 then put64(out, at, tpoff(sym) + addend) # TPOFF64
      when 23 then put32(out, at, tpoff(sym) + addend) # TPOFF32
      when 21 # DTPOFF32: the module's block is the thread pointer's once the call is gone (TLSLD), but not for a debugger
        put32(out, at, (alloc && !@shared ? tpoff(sym) : address(sym) - @tls_start) + addend)
      when 22 # GOTTPOFF
        op = sym.gottp >= 0 ? nil : relax_gottp(out, at)
        if op.nil?
          put32(out, at, got_slot(sym.gottp) + addend - place)
        else
          put_bytes(out, at - 3, op)
          put32(out, at, tpoff(sym) + addend + 4)
        end
      when 19 # TLSGD: data16 lea foo@tlsgd(%rip), %rdi; ... call __tls_get_addr -> mov %fs:0, %rax; lea foo@tpoff(%rax), %rax
        if @shared
          put32(out, at, got_slot(sym.gd) + addend - place)
          return 0
        end
        unless out.byteslice(at - 4, 4) == "\x66\x48\x8d\x3d".b
          raise Unsupported, "#{obj.name}(#{s.name}): a TLSGD sequence nfld does not know"
        end
        if sym.kind == SHARED # (... -> mov %fs:0, %rax; add foo@gottpoff(%rip), %rax)
          put_bytes(out, at - 4, [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, 0x48, 0x03, 0x05])
          put32(out, at + 8, got_slot(sym.gottp) - place - 12)
          return 1
        end
        put_bytes(out, at - 4, [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, 0x48, 0x8d, 0x80])
        put32(out, at + 8, tpoff(sym) + addend + 4)
        return 1
      when 34 # GOTPC32_TLSDESC: lea foo@tlsdesc(%rip), %rax -> mov $foo@tpoff, %rax, or mov foo@gottpoff(%rip), %rax
        if @shared
          put32(out, at, got_slot(sym.desc) + addend - place)
          return 0
        end
        rex = out.getbyte(at - 3)
        reg = out.getbyte(at - 1)
        unless (rex == 0x48 || rex == 0x4c) && out.getbyte(at - 2) == 0x8d && reg & 0xc7 == 5
          raise Unsupported, "#{obj.name}(#{s.name}): a TLSDESC sequence nfld does not know"
        end
        if sym.gottp >= 0
          out.setbyte(at - 2, 0x8b)
          put32(out, at, got_slot(sym.gottp) + addend - place)
        else
          put_bytes(out, at - 3, [rex == 0x4c ? 0x49 : 0x48, 0xc7, 0xc0 | reg >> 3])
          put32(out, at, tpoff(sym) + addend + 4)
        end
      when 35 # TLSDESC_CALL: call *foo@tlscall(%rax) -> nop
        put_bytes(out, at, [0x66, 0x90]) unless @shared
      when 20 # TLSLD: lea foo@tlsld(%rip), %rdi; call __tls_get_addr -> mov %fs:0, %rax
        if @shared
          put32(out, at, got_slot(@module_got) + addend - place)
          return 0
        end
        call = out.getbyte(at + 4)
        unless out.byteslice(at - 3, 3) == "\x48\x8d\x3d".b && (call == 0xe8 || call == 0xff)
          raise Unsupported, "#{obj.name}(#{s.name}): a TLSLD sequence nfld does not know"
        end
        put_bytes(out, at - 3, [0x66] * (call == 0xe8 ? 3 : 4) + [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0])
        return 1
      else
        raise Unsupported, "#{obj.name}(#{s.name}): relocation type #{type} is not supported"
      end
      0
    end

    def got_slot(i)
      raise Error, "internal: a relocation's GOT slot was not made" if i < 0
      @got_section.addr + 8 * i
    end

    def write_eh_frame(out, base, s)
      data = s.obj.data
      rels = relocations(s)
      s.records.each do |rec|
        next unless rec.live
        at = base + rec.new_pos
        out[at, rec.size] = data.byteslice(s.pos + rec.pos, rec.size)
        put32(out, at + 4, rec.new_pos + 4 - rec.cie.new_pos) unless rec.cie.nil?
        i = rec.rel_from
        while i < rec.rel_to
          sym = s.obj.symbol(rels[i + 1] >> 32)
          off = rels[i] - rec.pos
          place = s.addr + rec.new_pos + off
          if @riscv
            type = rels[i + 1] & 0xffffffff
            riscv_apply(out, at + off, place, type, sym, rels[i + 2], s) unless type == 0 || type == 51
            i += 3
            next
          end
          v = address(sym) + rels[i + 2]
          case rels[i + 1] & 0xffffffff
          when 0 then nil
          when 1, 257 then put64(out, at + off, v) # (x86-64's number, AArch64's)
          when 2, 4, 261 then put32(out, at + off, v - place)
          when 10, 11, 258 then put32(out, at + off, v)
          when 24, 260 then put64(out, at + off, v - place)
          else raise Unsupported, "#{s.obj.name}(.eh_frame): relocation type #{rels[i + 1] & 0xffffffff}"
          end
          i += 3
        end
      end
    end

    def write_own(out)
      @outs.each do |o|
        o.inputs.each do |s|
          next if !s.obj.nil? || s.data.nil? || !s.sources.nil?
          raise Error, "internal: #{s.name} changed its size" if s.data.bytesize != s.size
          out[file_pos(s), s.size] = s.data if s.size > 0
        end
      end
      @got.each_with_index do |(sym, what), i|
        v = case what
            when :addr then address(sym)
            when :tpoff then @shared || sym.kind < WEAK ? 0 : tpoff(sym)
            when :dtpoff then sym.nil? || sym.kind < WEAK ? 0 : address(sym) - @tls_start - (@riscv ? 0x800 : 0) # (RISC-V's DTV offsets)
            when :module then !@riscv && (@shared || (!sym.nil? && preemptible?(sym))) ? 0 : 1
            when :dynamic then @dynamic ? @dynamic_section.addr : 0
            else 0
            end
        put64(out, file_pos(@got_section) + 8 * i, v)
      end
      write_lazy(out) unless @lazies.empty?
      @plt.each_with_index do |(_, slot), i|
        off = @plt_head + plt_entry_size * i
        write_plt_entry(out, file_pos(@plt_section) + off, @plt_section.addr + off, got_slot(slot)) if slot >= 0
      end
      if @dynamic
        write_dynamic(out)
      else
        k = 0
        @got.each_with_index do |(sym, what), i|
          next unless what == :resolver
          out[file_pos(@rela_section) + 24 * k, 24] = [got_slot(i), @riscv ? 58 : @r_irelative, resolver(sym)].pack("Q<Q<Q<") # (58: R_RISCV_IRELATIVE)
          k += 1
        end
      end
      write_eh_hdr(out) unless @hdr_section.nil?
    end

    # An entry at `at` of the output, whose address is entry, that jumps to what a GOT slot has: jmp *slot(%rip); nops
    def write_plt_entry(out, at, entry, slot)
      return riscv_plt_entry(out, at, slot - entry) if @riscv
      put_bytes(out, at, [0xff, 0x25, 0, 0, 0, 0, 0x66, 0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0, 0x90])
      put32(out, at + 2, slot - (entry + 6))
    end

    # The functions found at their first call. An entry jumps through its slot, which is the entry's second instruction until the
    # function is known: that gives the relocation's number to the first entry, and it to the dynamic linker (.got.plt's third word).
    def write_lazy(out)
      plt = @plt_section.addr
      at = file_pos(@plt_section)
      got = @gotplt_section.addr
      words = [@dynamic_section.addr, 0, 0]
      put_bytes(out, at, [0xff, 0x35, 0, 0, 0, 0, 0xff, 0x25, 0, 0, 0, 0, 0x0f, 0x1f, 0x40, 0]) # push 8+got; jmp *16+got; nop
      put32(out, at + 2, got + 8 - plt - 6)
      put32(out, at + 8, got + 16 - plt - 12)
      rows = []
      @lazies.each_with_index do |sym, n|
        off = @plt_head + 16 * sym.plt
        slot = got + 24 + 8 * n
        put_bytes(out, at + off, [0xff, 0x25, 0, 0, 0, 0, 0x68, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0]) # jmp *slot; push n; jmp the first
        put32(out, at + off + 2, slot - plt - off - 6)
        put32(out, at + off + 7, n)
        put32(out, at + off + 12, -off - 16)
        words << plt + off + 6
        rows << slot << (sym.dyn << 32 | 7) << 0
      end
      out[file_pos(@gotplt_section), 8 * words.size] = words.pack("Q<*")
      out[file_pos(@jump_section), 8 * rows.size] = rows.pack("q<*")
    end

    def resolver(sym) = sym.section.nil? ? sym.value : sym.section.addr + sym.value

    def write_dynamic(out)
      words = [0, 0, 0, 0, 0, 0]
      @dynsyms.each do |s|
        weak = s.kind == WEAK || (s.kind < WEAK && s.weak_ref)
        type = s.type == STT_IFUNC && (s.canonical || s.kind < WEAK) ? 2 : s.type
        add_words(words, dynamic_string(s.plain_name), s, (weak ? 2 : s.unique && s.kind == STRONG ? 10 : 1) << 4 | type,
                  s.kind < WEAK ? 0 : s.other)
      end
      out[file_pos(@dynsym_section), 4 * words.size] = words.pack("V*")
      unless @relr_section.nil?
        # (a place in an input's section has its value from the relocation that was applied there; one in the GOT, from above)
        words = @relr_words.map { |out, at| out.nil? ? at : out.addr + at }
        out[file_pos(@relr_section), 8 * words.size] = words.pack("Q<*")
      end
      unless @rels.empty?
        rows = @rels.map do |s, off, type, sym, addend|
          at = s.addr + off
          wire = @riscv ? RISCV_DYNAMIC[type] : type # (the types here are x86-64's)
          case type
          when @r_relative then [at, wire, address(sym) + addend]
          when @r_irelative then [at, wire, resolver(sym)]
          when @r_tpoff, @r_desc then sym.dyn > 0 && preemptible?(sym) ? [at, sym.dyn << 32 | wire, 0] : [at, wire, address(sym) - @tls_start]
          else [at, (sym.nil? ? 0 : sym.dyn << 32) | wire, addend]
          end
        end
        head = rows.first(@relative_count).sort_by(&:first)
        out[file_pos(@rela_section), 24 * rows.size] = (head + rows.drop(@relative_count)).flatten.pack("q<*")
      end
      rows = @dynamic_rows.map do |tag, what, of|
        v = case what
            when :number then of
            when :symbol then address(of)
            when :address then @by_name[of].addr
            else @by_name[of].size
            end
        [tag, v]
      end
      out[file_pos(@dynamic_section), 16 * rows.size] = rows.flatten.pack("q<*")
    end

    def file_pos(s) = s.out.pos + s.addr - s.out.addr

    # .eh_frame_hdr: the FDEs by their functions' addresses, for the unwinder's binary search
    def write_eh_hdr(out)
      hdr = @hdr_section.addr
      rows = []
      @eh_sections.each do |s|
        rels = nil
        s.records.each do |rec|
          next if !rec.live || rec.cie.nil?
          rels ||= relocations(s)
          i = rec.rel_from
          rows << [address(s.obj.symbol(rels[i + 1] >> 32)) + rels[i + 2], s.addr + rec.new_pos]
        end
      end
      rows.sort_by!(&:first)
      at = file_pos(@hdr_section)
      put_bytes(out, at, [1, 0x1b, 0x03, 0x3b])
      put32(out, at + 4, @eh_sections.map(&:addr).min - hdr - 4)
      put32(out, at + 8, rows.size)
      out[at + 12, 8 * rows.size] = rows.flat_map { |pc, fde| [pc - hdr & 0xffffffff, fde - hdr & 0xffffffff] }.pack("V*")
    end

    def write_headers(out, tail)
      shstr = "\0".b
      names = @outs.map { |o| add_string(shstr, o.name) }
      tables = []
      if @o.strip < 2
        symtab, strtab, locals = symbol_table
        pos = Nfld.align(@file_end, 8)
        tail << "\0".b * (pos - @file_end) << symtab
        tables << [add_string(shstr, ".symtab"), 2, pos, symtab.bytesize, @outs.size + 2, locals, 8, 24]
        tables << [add_string(shstr, ".strtab"), 3, @file_end + tail.bytesize, strtab.bytesize, 0, 0, 1, 0]
        tail << strtab
        if @o.emit_relocs # (by the numbers that symbol_table has given)
          emitted_relocations.each do |out, table|
            at = Nfld.align(@file_end + tail.bytesize, 8)
            tail << "\0".b * (at - @file_end - tail.bytesize)
            tables << [add_string(shstr, ".rela#{out.name}"), SHT_RELA, at, table.bytesize, @outs.size + 1, out.index, 8, 24, 0x40]
            tail << table
          end
        end
      end
      name = add_string(shstr, ".shstrtab")
      tables << [name, 3, @file_end + tail.bytesize, shstr.bytesize, 0, 0, 1, 0]
      tail << shstr
      shoff = Nfld.align(@file_end + tail.bytesize, 8)
      tail << "\0".b * (shoff - @file_end - tail.bytesize) << "\0".b * 64
      @outs.each_with_index do |o, i|
        tail << [names[i], o.type, o.flags, o.addr, o.pos, o.size, o.link.nil? ? 0 : @by_name[o.link].index, o.info, o.align, o.entsize]
               .pack("VVQ<Q<Q<Q<VVQ<Q<")
      end
      tables.each { |n, type, pos, size, link, info, align, ent, flags| tail << [n, type, flags || 0, 0, pos, size, link, info, align, ent].pack("VVQ<Q<Q<Q<VVQ<Q<") }
      shnum = 1 + @outs.size + tables.size
      out[0, 64] = "\x7fELF\x02\x01\x01".b + (@gnu_abi ? "\x03".b : "\0".b) + "\0".b * 8 +
                   [@pic ? 3 : 2, @machine, 1, entry_address, 64, shoff, @riscv ? @elf_flags : 0, 64, 56, @phnum, 64, shnum, shnum - 1].pack("vvVQ<Q<Q<Vvvvvvv")
      heads = program_headers
      out[64, heads.bytesize] = heads
    end

    def entry_address
      entry = @globals[@o.entry]
      entry.nil? ? 0 : address(entry)
    end

    def add_string(table, s)
      at = table.bytesize
      table << s << "\0"
      at
    end

    # --error-rwx-segments: a PT_LOAD that is writable and executable
    def check_rwx(heads)
      return unless @o.error_rwx
      (heads.bytesize / 56).times do |i|
        type, flags = heads.byteslice(56 * i, 8).unpack("VV")
        raise Error, "a segment is writable and executable (--error-rwx-segments)" if type == 1 && flags == 7
      end
    end

    # The alignment of a PT_LOAD: the page's, or that of its most aligned section when that is more (an object of
    # __attribute__((aligned(16384)))). The kernel and ld.so place a position-independent image at a multiple of the
    # largest one, which is what keeps such a section's address aligned at run time. Only where the segment's address
    # and file position agree for it, which is what ld.so asks of every PT_LOAD.
    def load_align(pos, addr, memsz)
      align = @page
      @outs.each do |out|
        next if out.flags & SHF_ALLOC == 0 || out.addr < addr || out.addr >= addr + memsz
        next if out.type == SHT_NOBITS && out.flags & SHF_TLS != 0 # (.tbss: PT_TLS has its alignment)
        align = out.align if out.align > align
      end
      (addr - pos) % align == 0 ? align : @page
    end

    def program_headers
      heads = "".b
      ph = lambda do |type, flags, pos, addr, filesz, memsz, align|
        heads << [type, flags, pos, addr, addr, filesz, memsz, align].pack("VVQ<Q<Q<Q<Q<Q<")
      end
      unless @interp.nil?
        ph.(6, 4, 64, @base + 64, 56 * @phnum, 56 * @phnum, 8)
        ph.(3, 4, file_pos(@interp), @interp.addr, @interp.size, @interp.size, 1)
      end
      @segments.each { |flags, pos, addr, filesz, memsz| ph.(1, flags, pos, addr, filesz, memsz, @o.magic ? @magic_align : load_align(pos, addr, memsz)) }
      (@loads_max - @segments.size + @o.spare_headers).times { ph.(0, 0, 0, 0, 0, 0, 0) }
      ph.(2, 6, file_pos(@dynamic_section), @dynamic_section.addr, @dynamic_section.size, @dynamic_section.size, 8) if @dynamic
      @outs.each { |o| ph.(4, 4, o.pos, o.addr, o.size, o.size, o.align) if o.type == SHT_NOTE && o.flags & SHF_ALLOC != 0 }
      ph.(0x6474e553, 4, file_pos(@property), @property.addr, @property.size, @property.size, 8) unless @property.nil?
      unless @tls.nil?
        filesz = @tls.sum { |o| o.type == SHT_NOBITS ? 0 : o.size }
        ph.(7, 4, @tls[0].pos, @tls_start, filesz, @tls_size, @tls_align)
      end
      ph.(0x6474e550, 4, file_pos(@hdr_section), @hdr_section.addr, @hdr_section.size, @hdr_section.size, 4) unless @hdr_section.nil?
      ph.(0x6474e551, @o.exec_stack ? 7 : 6, 0, 0, 0, @o.stack_size, 16) # (PT_GNU_STACK)
      if @relro
        first = @outs.find { |o| relro?(o) }
        size = @relro[1] - @relro[0]
        ph.(0x6474e552, 4, first.pos, @relro[0], size, size, 1)
      else
        ph.(0, 0, 0, 0, 0, 0, 0)
      end
      raise Error, "internal: #{heads.bytesize / 56} program headers, not #{@phnum}" if heads.bytesize != 56 * @phnum
      check_rwx(heads)
      heads
    end

    # -Map: the output sections, what each has of which file, and the globals there
    def write_map
      text = "Address          Size     Align Out     In      Symbol\n".dup
      row = ->(addr, size, align, what) { text << format("%016x %8x %5d %s\n", addr, size, align, what) }
      names = {}
      @globals.each_value { |s| (names[s.section] ||= []) << s if s.kind >= WEAK && !s.section.nil? }
      @outs.each do |o|
        row.(o.addr, o.size, o.align, o.name)
        o.inputs.each do |s|
          row.(s.addr, s.size, s.align, "        #{s.obj.nil? ? "<nfld>" : s.obj.name}:(#{s.name})")
          names[s]&.sort_by(&:value)&.each { |sym| row.(s.addr + sym.value, sym.size, 0, "                #{sym.name}") }
        end
      end
      @o.map == "-" ? $stdout.write(text) : File.binwrite(@o.map, text)
    end

    # The output's symbols: each file's own (not a section's, nor a compiler's .L label), then the globals.
    def symbol_table
      strtab = "\0".b
      words = [0, 0, 0, 0, 0, 0] # (32-bit ones, six a symbol)
      emit_section_symbols(words) if @o.emit_relocs
      labels = @riscv && @o.emit_relocs
      # (-x, which a relocation that is kept cannot go with: it names them)
      (@o.discard_all && !@o.emit_relocs ? [] : @objects).each do |obj|
        table = obj.symtab
        data = obj.data
        first = obj.symtab_at
        i = 1
        while i < obj.first_global
          w = table.nil? ? data.byteslice(first + 24 * i, 8).unpack1("Q<") : table[3 * i]
          type = w >> 32 & 15
          # (RISC-V's %pcrel_lo names the label of its auipc: a relocation that is kept needs it. A label is asked for before
          # its symbol, which is then not made: RISC-V's code has one at every other instruction)
          named = type == STT_SECTION ? 0 : obj.name_kind(w)
          if named == 2 || (named == 1 && labels)
            sym = obj.symbol(i)
            if type == STT_FILE || (sym.kind >= WEAK && (sym.section.nil? || !sym.section.out.nil?))
              name = obj.name_at(w)
              unless dropped_name?(name)
                emit_symbol(sym, words.size / 6) if @o.emit_relocs
                add_symbol(words, strtab, name, sym, w >> 32 & 255, 0)
              end
            end
          end
          i += 1
        end
      end
      locals = words.size / 6
      @globals.each_value do |sym|
        next if sym.kind == LAZY || (sym.kind == UNDEF && !(sym.weak_ref && !sym.wanted) && sym.dyn < 0)
        next if dropped_name?(sym.name)
        weak = sym.kind == WEAK || (sym.kind < WEAK && sym.weak_ref)
        emit_symbol(sym, words.size / 6) if @o.emit_relocs
        add_symbol(words, strtab, sym.name, sym, (weak ? 2 : sym.unique && sym.kind == STRONG ? 10 : 1) << 4 | sym.type, sym.other)
      end
      [words.pack("V*"), strtab, locals]
    end

    def dropped_name?(name) = !@o.retained.nil? && !@o.retained.key?(name)

    def add_symbol(words, strtab, name, sym, info, other)
      add_words(words, add_string(strtab, name), sym, info, other)
    end

    def add_words(words, name, sym, info, other)
      other |= 0x80 if sym.pcs
      @gnu_abi = true if info >> 4 == 10 || info & 15 == STT_IFUNC
      if info & 15 == STT_FILE || (sym.kind >= WEAK && sym.section.nil?)
        shndx = SHN_ABS
        value = sym.value
      elsif sym.kind < WEAK
        shndx = 0
        value = sym.canonical ? address(sym) : 0
      else
        shndx = sym.section.out.index
        value = sym.section.addr + sym.value - (info & 15 == STT_TLS ? @tls_start : 0)
        value = address(sym) if sym.canonical && info & 15 != STT_IFUNC # (.dynsym's of an IFUNC: a function, the PLT entry)
      end
      words << name << (info | other << 8 | shndx << 16) << (value & 0xffffffff) << (value >> 32 & 0xffffffff) <<
        (sym.size & 0xffffffff) << (sym.size >> 32)
    end
  end

  # -r: one object of several. The sections of the same name and kind follow each other, those of a COMDAT group stay apart with
  # their group, and the relocations stay, with the symbols' new numbers.
  class PartialLinker < Linker
    SHF_GROUP = 0x200

    def link
      read_all
      assign_defsyms
      check
      assign
      number_symbols
      tables = @kept.map { |out| relocation_table(out) }
      check
      write(tables)
      write_dependencies unless @o.dependency_file.nil?
    end

    # The output's sections, in the order in which the inputs have them
    def assign
      @kept = []
      kinds = {}
      @objects.each do |obj|
        linked = {} # (SHF_LINK_ORDER: what a section goes with)
        obj.sections.each { |s| s&.followers&.each { |f| linked[f] = s } }
        obj.sections.each do |s|
          next if s.nil? || !s.live
          next if @o.strip > 0 && s.flags & SHF_ALLOC == 0 && s.name.start_with?(".debug", ".zdebug", ".stab", ".line", ".gdb_index")
          s.flags &= ~SHF_GROUP if s.group.nil?
          align = s.align
          unless s.name != ".eh_frame" || s.group
            split_eh_frame(s)
            close_eh_frame(s)
          end
          key = [s.name, s.type, s.flags, s.entsize]
          out = s.group || linked.key?(s) ? nil : kinds[key]
          if out.nil?
            out = OutSection.new(s.name, s.type, s.flags, 0)
            out.entsize = s.entsize
            out.link = linked[s]
            @kept << out
            out.info = @kept.size # (the number of its symbol)
            kinds[key] = out unless s.group || linked.key?(s)
          end
          s.out = out
          s.addr = Nfld.align(out.size, s.align)
          out.size = s.addr + s.size
          out.align = align if align > out.align
          out.inputs << s
        end
      end
      note = @o.machine == AARCH64 ? Aarch64Linker.property_note(Aarch64Linker.features(@objects, false)) : nil
      unless note.nil?
        section = Section.new(nil, ".note.gnu.property", SHT_NOTE, SHF_ALLOC, note.bytesize, 8, 0)
        section.data = note
        section.addr = 0
        out = OutSection.new(section.name, SHT_NOTE, SHF_ALLOC, 0)
        out.size = note.bytesize
        out.align = 8
        out.inputs << section
        section.out = out
        @kept << out
        out.info = @kept.size
      end
      @groups_kept = @objects.flat_map { |obj| obj.groups.map { |sym, members| [obj, sym, members.reject { |s| s.out.nil? }] } }
      @groups_kept.reject! { |_, _, members| members.empty? }
      @kept.each_with_index { |out, i| out.index = 1 + @groups_kept.size + i }
    end

    # The symbol table: a symbol for each section, the files' own, then the globals that a file names. dyn: a symbol's number
    def number_symbols
      strtab = "\0".b
      words = [0] * 6
      @kept.each { |out| words << 0 << (3 | out.index << 16) << 0 << 0 << 0 << 0 }
      @objects.each do |obj|
        table = obj.symtab
        data = obj.data
        first = obj.symtab_at
        i = 1
        while i < obj.first_global
          w = table.nil? ? data.byteslice(first + 24 * i, 8).unpack1("Q<") : table[3 * i]
          sym = obj.symbol(i)
          if w >> 32 & 15 != STT_SECTION && sym.kind >= WEAK && (sym.section.nil? || !sym.section.out.nil?)
            sym.dyn = words.size / 6
            add_symbol(words, strtab, obj.name_at(w), sym, w >> 32 & 255, w >> 40 & 255)
          end
          i += 1
        end
      end
      @groups_kept.each_with_index do |(obj, number, _), i| # (a name for a group only, which gas has in the group's section)
        sym = obj.symbol(number)
        next if number >= obj.first_global || sym.dyn >= 0 || obj.sym_word(number) >> 32 & 15 == STT_SECTION
        sym.dyn = words.size / 6
        words << add_string(strtab, obj.symbol_name(number)) << (1 + i << 16) << 0 << 0 << 0 << 0
      end
      @locals = words.size / 6
      @objects.each { |obj| obj.symbols.drop(obj.first_global).each { |sym| add_global(words, strtab, sym) } }
      @o.defsyms.each { |name, _| add_global(words, strtab, @globals[name]) }
      @o.undefined.each { |name| add_global(words, strtab, @globals[name]) }
      @symtab = words.pack("V*")
      @strtab = strtab
    end

    def add_global(words, strtab, sym)
      return if sym.dyn >= 0
      sym.dyn = words.size / 6
      if sym.kind == COMMON
        words << add_string(strtab, sym.name) << (1 << 4 | sym.type | sym.other << 8 | SHN_COMMON << 16) <<
          sym.value << 0 << (sym.size & 0xffffffff) << (sym.size >> 32)
      elsif sym.kind < WEAK || (!sym.section.nil? && sym.section.out.nil?)
        words << add_string(strtab, sym.name) << ((sym.weak_ref ? 2 : 1) << 4 | (sym.type == STT_TLS ? STT_TLS : 0) | sym.other << 8) << 0 << 0 << 0 << 0
      else
        add_symbol(words, strtab, sym.name, sym, (sym.kind == WEAK ? 2 : sym.unique ? 10 : 1) << 4 | sym.type, sym.other)
      end
    end

    def relocation_table(out)
      table = "".b
      out.inputs.each do |s|
        next if s.rela.nil?
        rels = relocations(s)
        if s.records.nil?
          renumber(s, rels, 0, rels.size, s.addr)
        else
          kept = []
          s.records.each do |rec|
            next unless rec.live
            renumber(s, rels, rec.rel_from, rec.rel_to, s.addr + rec.new_pos - rec.pos)
            kept.concat(rels[rec.rel_from...rec.rel_to])
          end
          rels = kept
        end
        table << rels.pack("q<*")
      end
      table
    end

    # The relocations rels[i...n]: their places are `by` further, and a section's own symbol is the output section's.
    def renumber(s, rels, i, n, by)
      obj = s.obj
      while i < n
        rels[i] += by
        info = rels[i + 1]
        number = info >> 32
        if number != 0
          sym = obj.symbol(number)
          to = sym.dyn
          if sym.name.nil? && sym.type == STT_SECTION
            of = sym.section
            to = -1
            if sym.kind >= WEAK && !of.out.nil?
              to = of.out.info
              rels[i + 2] += of.addr
            end
          end
          if to >= 0
            rels[i + 1] = to << 32 | info & 0xffffffff
          else # (what debug information says about a dropped function)
            error("undefined symbol a dropped section of the file, used in #{obj.name}(#{s.name})") if s.flags & SHF_ALLOC != 0
            rels[i + 1] = 0
            rels[i + 2] = 0
          end
        end
        i += 3
      end
    end

    def write(tables)
      File.delete(@o.out) if File.file?(@o.out)
      File.binwrite(@o.out, "")
      write_object(tables)
    rescue Error, SystemCallError
      File.delete(@o.out) if File.file?(@o.out)
      raise
    end

    def write_object(tables)
      @names = "\0".b
      @heads = "\0".b * 64
      @at = 64
      with_table = @kept.zip(tables).reject { |_, table| table.empty? }
      numbers = {} # (an output section -> its relocations' section)
      with_table.each_with_index { |(out, _), i| numbers[out] = 1 + @groups_kept.size + @kept.size + i }
      note = 1 + @groups_kept.size + @kept.size + with_table.size
      @groups_kept.each do |obj, number, members|
        sym = obj.symbol(number)
        named = sym.name.nil? && sym.type == STT_SECTION ? sym.section.out.info : sym.dyn
        raise Error, "#{obj.name}: a section group without a name" if named < 0
        outs = members.map(&:out).uniq
        words = [1] + outs.map(&:index) + outs.filter_map { |out| numbers[out] }
        put(".group", SHT_GROUP, 0, words.pack("V*"), 4, 4, note + 1, named)
      end
      @kept.each do |out|
        link = out.link.nil? || out.link.out.nil? ? 0 : out.link.out.index
        put(out.name, out.type, out.flags, out.type == SHT_NOBITS ? nil : contents(out), out.align, out.entsize, link, 0, out.size)
      end
      with_table.each do |out, table|
        put(".rela#{out.name}", SHT_RELA, 0x40 | out.flags & SHF_GROUP, table, 8, 24, note + 1, out.index)
      end
      put(".note.GNU-stack", SHT_PROGBITS, @o.exec_stack ? SHF_EXEC : 0, "", 1)
      put(".symtab", 2, 0, @symtab, 8, 24, note + 2, @locals)
      put(".strtab", 3, 0, @strtab, 1)
      put(".shstrtab", 3, 0, "", 1)
      count = @heads.bytesize / 64
      raise Unsupported, "-r: more than 65279 sections" if count >= 0xff00
      at = @heads.bytesize - 64 # (its own names are known now)
      @heads[at + 24, 16] = [@at, @names.bytesize].pack("Q<Q<")
      File.binwrite(@o.out, @names, @at)
      place = Nfld.align(@at + @names.bytesize, 8)
      File.binwrite(@o.out, @heads, place)
      head = "\x7fELF\x02\x01\x01".b + (@gnu_abi ? "\x03".b : "\0".b) + "\0".b * 8 +
             [1, @machine, 1, 0, 0, place, @riscv ? @elf_flags : 0, 64, 0, 0, 64, count, count - 1].pack("vvVQ<Q<Q<Vvvvvvv")
      File.binwrite(@o.out, head, 0)
    end

    # The next section: its bytes (nil: it has none) and its header
    def put(name, type, flags, bytes, align, entsize = 0, link = 0, info = 0, size = bytes.bytesize)
      @at = Nfld.align(@at, align)
      @heads << [add_string(@names, name), type, flags, 0, @at, size, link, info, align, entsize].pack("VVQ<Q<Q<Q<VVQ<Q<")
      return if bytes.nil? || bytes.empty?
      File.binwrite(@o.out, bytes, @at)
      @at += size
    end

    def contents(out)
      text = "".b
      out.inputs.each do |s|
        text << gap(out, s.addr - text.bytesize) if s.addr > text.bytesize
        if s.records.nil?
          text << (s.obj.nil? ? s.data : s.obj.bytes(s))
        else
          s.records.each { |rec| text << record(s, rec) if rec.live }
        end
      end
      text
    end

    # What is between two inputs: zeros, but no-operations in RISC-V's code, which is run into (a function's last instructions
    # are not all jumps, and the next link's relaxation counts on instructions)
    def gap(out, size)
      return "\0".b * size unless @riscv && out.flags & SHF_EXEC != 0
      (size % 4 == 2 ? "\x01\0".b : "".b) + "\x13\0\0\0".b * (size / 4)
    end

    # A record of .eh_frame, which says how far before it its CIE is
    def record(s, rec)
      bytes = s.obj.data.byteslice(s.pos + rec.pos, rec.size)
      put32(bytes, 4, rec.new_pos + 4 - rec.cie.new_pos) unless rec.cie.nil?
      bytes
    end
  end

  # The machine of the first object file or shared library, when no -m says it
  def self.machine_of(options)
    options.inputs.each do |kind, path|
      next if kind != :file || !File.file?(path)
      head = File.binread(path)  # (the native build has no binread of a part, and maps the file)
      return RISCV if Elf32.object?(head, 0, head.bytesize)
      next if head.bytesize < 20 || !head.start_with?("\x7fELF\x02\x01".b)
      machine = head.byteslice(18, 2).unpack1("v")
      return machine if MACHINES.key?(machine)
    end
    X86_64
  end

  def self.linker_for(options)
    return PartialLinker.new(options) if options.relocatable
    if options.machine == AARCH64
      return options.scripts.empty? ? Aarch64Linker.new(options) : Aarch64ScriptLinker.new(options)
    end
    options.scripts.empty? ? Linker.new(options) : ScriptLinker.new(options)
  end

  def self.main(argv)
    if argv == ["--version"] || argv == ["-v"] || argv == ["-V"]
      puts "nfld (nfcxx) linker for ELF (x86-64, AArch64, riscv64) and macOS (arm64); takes the options of GNU ld or Apple's"
      return 0
    end
    if mach_line?(argv)
      options = parse_mach(argv)
      raise Error, "no input files" if options.inputs.empty?
      (options.kind == 1 ? MachPartial : MachLinker).new(options).link
      return 0
    end
    options = parse(argv)
    raise Error, "no input files" if options.inputs.none? { |kind, _| kind == :file || kind == :lib }
    options.machine ||= machine_of(options)
    if options.machine == AARCH64 && (options.emit_relocs || options.magic)
      raise Unsupported, "--emit-relocs, -n and -N: x86-64 and riscv64 only"
    end
    check_debug_file(options)
    linker = linker_for(options)
    linker.link
    add_gdb_index(options)
    split_debug(options)
    Elf32.narrow(options.out) if options.elf32 && linker.rv32
    0
  rescue Unsupported => e
    $stderr.puts "nfld: #{e.message}"
    3
  rescue Error, SystemCallError => e
    $stderr.puts "nfld: #{e.message}"
    1
  end
end

require_relative "nfld-lto"
require_relative "nfld-aarch64"
require_relative "nfld-macho"

require_relative "nfld-script"
require_relative "nfld-zstd"
require_relative "nfld-riscv"
require_relative "nfld-deflate"
require_relative "nfld-zstd-out"
require_relative "nfld-emit"
require_relative "nfld-debugfile"
require_relative "nfld-gdb-index"
require_relative "nfld-elf32"

exit Nfld.main(ARGV) if $PROGRAM_NAME == __FILE__
