#!/usr/bin/env ruby
# nfld: a linker for static x86-64 ELF executables (docs/notes/nfld.md).
#
#   ruby scripts/nfld.rb [ld options] -o OUT FILE.o ARCHIVE.a -lNAME ...
#
# It takes the command line gcc and clang give ld for -static (gcc -B scripts/nfld-bin -static ...). What it does not do is an
# error, not a guess: shared libraries, -pie, -shared, -r, linker scripts other than INPUT and GROUP, and other machines.
#
# The steps, each a method of Linker#link: read the inputs (an archive member only when it defines a name that is undefined),
# lay the live input sections out in output sections (assign, layout), scan the relocations for what needs a GOT slot or an
# IFUNC's PLT entry, give addresses, copy the sections and apply the relocations, write the file.

module Nfld
  class Error < StandardError; end

  SHF_WRITE = 1
  SHF_ALLOC = 2
  SHF_EXEC = 4
  SHF_TLS = 0x400
  SHF_EXCLUDE = 0x80000000
  SHT_PROGBITS = 1
  SHT_RELA = 4
  SHT_NOTE = 7
  SHT_NOBITS = 8
  SHT_INIT_ARRAY = 14
  SHT_FINI_ARRAY = 15
  SHT_PREINIT_ARRAY = 16
  SHT_GROUP = 17
  SHT_UNWIND = 0x70000001
  STT_SECTION = 3
  STT_FILE = 4
  STT_TLS = 6
  STT_IFUNC = 10
  SHN_ABS = 0xfff1
  SHN_COMMON = 0xfff2

  PAGE = 0x1000
  BASE = 0x400000

  def self.align(n, a) = a > 1 ? (n + a - 1) / a * a : n

  # An input file's section that goes to the output. addr is its place once the layout is made.
  class Section
    attr_accessor :obj, :name, :type, :flags, :size, :align, :pos, :rela, :out, :addr, :live, :records, :data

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
    end
  end

  class OutSection
    attr_accessor :name, :type, :flags, :align, :size, :addr, :pos, :inputs, :rank, :index, :entsize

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
    end
  end

  # A symbol: a global one, shared by every file that names it, or a file's own. kind: 0 undefined, 1 an archive member's (not
  # read), 2 weak, 3 common, 4 defined.
  UNDEF = 0
  LAZY = 1
  WEAK = 2
  COMMON = 3
  STRONG = 4
  class Symbol_
    attr_accessor :name, :kind, :section, :value, :size, :type, :other, :obj, :got, :gottp, :plt, :weak_ref, :archive, :member, :linker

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
    end
  end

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
    attr_reader :name, :data, :base, :sections, :symtab, :nsyms, :symbols, :first_global
    attr_accessor :exec_stack

    def initialize(name, data, base, size)
      @name = name
      @data = data
      @base = base
      @size = size
      @exec_stack = false
      raise Error, "#{name}: not an ELF file" unless size >= 64 && data.byteslice(base, 4) == "\x7fELF".b
      unless data.getbyte(base + 4) == 2 && data.getbyte(base + 5) == 1 && u16(18) == 62
        raise Error, "#{name}: not a file for little-endian x86-64"
      end
      raise Error, "#{name}: a shared library, which nfld does not link yet (only static executables)" if u16(16) == 3
      raise Error, "#{name}: not a relocatable object (type #{u16(16)})" unless u16(16) == 1
    end

    def u16(at) = @data.getbyte(@base + at) | @data.getbyte(@base + at + 1) << 8

    def cstring(at)
      stop = @data.index("\0", at)
      @data.byteslice(at, stop - at)
    end

    def symbol_name(i) = cstring(@strtab + (@symtab[3 * i] & 0xffffffff))

    # The sections and symbols; groups: the names of the COMDAT groups taken so far.
    def read(groups)
      shoff = @data.byteslice(@base + 40, 8).unpack1("Q<")
      num = u16(60)
      raise Error, "#{@name}: too many sections" if num == 0 || shoff + 64 * num > @size
      heads = @data.byteslice(@base + shoff, 64 * num).unpack("Q<*")  # eight words a section
      names = @base + heads[8 * u16(62) + 3]
      @sections = Array.new(num)
      @symtab = []
      @nsyms = 0
      @first_global = 0
      group_heads = []
      relas = []
      i = 1
      while i < num
        h = 8 * i
        w = heads[h]
        type = w >> 32
        flags = heads[h + 1]
        pos = @base + heads[h + 3]
        size = heads[h + 4]
        link = heads[h + 5] & 0xffffffff
        info = heads[h + 5] >> 32
        raise Error, "#{@name}: section #{i} is outside the file" if type != SHT_NOBITS && pos - @base + size > @size
        case type
        when 0, 3 # (none, a string table)
        when 2
          @symtab = @data.byteslice(pos, size).unpack("Q<*")
          @nsyms = @symtab.size / 3
          @first_global = info
          @strtab = @base + heads[8 * link + 3]
        when SHT_RELA then relas << info << pos << size
        when 9 then raise Error, "#{@name}: SHT_REL relocations"
        when 18 then raise Error, "#{@name}: more than 65279 sections"
        when SHT_GROUP then group_heads << pos << size << info
        else
          name = cstring(names + (w & 0xffffffff))
          if name == ".note.GNU-stack"
            @exec_stack = true if flags & SHF_EXEC != 0
          elsif flags & SHF_EXCLUDE == 0 && name != ".note.gnu.property" && type != 0x6fff4c03 # (.llvm_addrsig)
            raise Error, "#{@name}: compressed section #{name}" if flags & 0x800 != 0
            @sections[i] = Section.new(self, name, type, flags, size, heads[h + 6], pos)
          end
        end
        i += 1
      end
      @symbols = Array.new(@nsyms)
      take_groups(group_heads, groups)
      relas.each_slice(3) do |of, pos, size|
        s = @sections[of]
        s.rela = [pos, size] if !s.nil? && size > 0
      end
    end

    # A COMDAT group whose name another file's group had is dropped with its sections.
    def take_groups(heads, groups)
      heads.each_slice(3) do |pos, size, sym|
        words = @data.byteslice(pos, size).unpack("V*")
        next if words[0] & 1 == 0
        name = symbol_name(sym)
        if name.empty? # (a section symbol names the group by its section)
          sec = @sections[@symtab[3 * sym] >> 48]
          name = sec.nil? ? "" : sec.name
        end
        if groups.key?(name)
          words.drop(1).each { |m| @sections[m].live = false unless @sections[m].nil? }
        else
          groups[name] = true
        end
      end
    end

    # The file's own symbol i (a global's is put in symbols when the file is read)
    def symbol(i)
      s = @symbols[i]
      return s unless s.nil?
      w = @symtab[3 * i]
      s = Symbol_.new(nil)
      s.obj = self
      s.type = w >> 32 & 15
      s.value = @symtab[3 * i + 1]
      s.size = @symtab[3 * i + 2]
      shndx = w >> 48
      if shndx == SHN_ABS
        s.kind = STRONG
      elsif shndx != 0
        s.section = @sections[shndx]
        s.kind = s.section.nil? || !s.section.live ? UNDEF : STRONG
        s.weak_ref = false
      end
      @symbols[i] = s
    end
  end

  class Archive
    attr_reader :name, :data

    def initialize(name, data)
      @name = name
      @data = data
      @long = nil
      @read = {}
      raise Error, "#{name}: a thin archive" if data.start_with?("!<thin>\n")
    end

    def header(at)
      size = @data.byteslice(at + 48, 10).to_i
      [@data.byteslice(at, 16).rstrip, at + 60, size]
    end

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
        yield at unless name == "/" || name == "/SYM64/" || name == "//"
        @long = pos if name == "//"
        at = pos + size + (size & 1)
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
      ObjectFile.new("#{@name}(#{name.delete_suffix("/")})", @data, pos, size)
    end
  end

  Options = Struct.new(:out, :entry, :strip, :eh_hdr, :paths, :inputs, :undefined, :relro, :exec_stack, :gc, :trace)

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

  # The command line, as gcc and clang write it for ld. inputs: [:file, path], [:lib, name] and [:whole, true or false]
  def self.parse(argv)
    o = Options.new("a.out", "_start", 0, false, [], [], [], true, false, false, false)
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
      when "-e", "-entry" then o.entry = value.(a)
      when /\A-entry=(.*)/ then o.entry = $1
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
      when "-eh-frame-hdr" then o.eh_hdr = true
      when "-no-eh-frame-hdr" then o.eh_hdr = false
      when "-t", "-trace" then o.trace = true
      when "-m"
        m = value.(a)
        raise Error, "-m #{m}: only elf_x86_64" unless m == "elf_x86_64"
      when "-z"
        z = value.(a)
        case z
        when "relro" then o.relro = true
        when "norelro" then o.relro = false
        when "execstack" then o.exec_stack = true
        when "now", "lazy", "noexecstack", "separate-code", "noseparate-code", "defs" then nil
        when "max-page-size=4096", "max-page-size=0x1000", "common-page-size=4096", "common-page-size=0x1000" then nil
        else raise Error, "-z #{z}: not supported"
        end
      when "-plugin", "-dynamic-linker" then value.(a)
      when "-static", "-no-pie", "-no-dynamic-linker", "-Bstatic", "-dn", "-non_shared", "-as-needed", "-no-as-needed",
           "-push-state", "-pop-state", "-start-group", "-end-group", "-(", "-)", "-X", "-discard-locals", "-no-undefined",
           "-nostdlib", "-sort-common", "-warn-common", "-fatal-warnings", "-no-fatal-warnings", "-relax", "-no-relax"
        nil
      when /\A-plugin-opt=/, /\A-hash-style=/, /\A-build-id/, /\A-O\d?\z/, /\A-color-diagnostics/, /\A-sort-section=/ then nil
      when "-gc-sections", "-no-gc-sections", "-print-gc-sections"
        nil # (nothing is dropped: the output is larger, not wrong)
      when "-pie", "-static-pie", "-pic-executable" then raise Error, "#{a}: only static executables at a fixed address (-static, -no-pie)"
      when "-shared", "-Bshareable", "-Bdynamic", "-r", "-relocatable", "-T", "-script", /\A-script=/, "-Map", /\A-Map=/, /\A-defsym/,
           /\A-wrap/, /\A-version-script/
        raise Error, "#{a}: not supported yet"
      when /\A-./ then raise Error, "unknown option #{a}"
      else o.inputs << [:file, a]
      end
      i += 1
    end
    o
  end

  # The output section of an input section's name: .text.foo is .text's. Names that are C identifiers keep their own, for the
  # __start_ and __stop_ symbols.
  PREFIXES = %w[.data.rel.ro .text .rodata .data .bss .tdata .tbss .init_array .fini_array .preinit_array .gcc_except_table
                .ldata .lrodata .lbss].freeze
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
    def initialize(options)
      @o = options
      @objects = []
      @globals = {}
      @groups = {}
      @loads = []      # the archive members to read: [archive, place]
      @errors = []
      @got = []        # [symbol, :addr or :tpoff], a word each
      @iplt = []       # the IFUNC symbols, by PLT entry
      @outs = []
      @by_name = {}
      @tls_start = 0
      @tls_end = 0
      @got_section = nil
      @iplt_section = nil
      @rela_section = nil
      @hdr_section = nil
      @eh_sections = []
    end

    def link
      @o.undefined.each { |n| reference(global(n), false) }
      reference(global(@o.entry), false)
      read_inputs
      check
      make_common
      assign
      scan
      synthesize
      layout
      define_linker_symbols
      check
      write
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
      @globals[name] = Symbol_.new(name)
    end

    def read_inputs
      whole = false
      @o.inputs.each do |kind, what|
        case kind
        when :whole then whole = what
        when :lib then read_file(find_library(what), whole)
        else read_file(what, whole)
        end
      end
    end

    def find_library(name)
      file = name.start_with?(":") ? name[1..] : "lib#{name}.a"
      dir = @o.paths.find { |d| File.file?(File.join(d, file)) }
      raise Error, "cannot find -l#{name} (#{file} in the -L directories)" if dir.nil?
      File.join(dir, file)
    end

    def read_file(path, whole)
      raise Error, "cannot open #{path}" unless File.file?(path)
      data = File.binread(path)
      if data.start_with?("!<arch>\n") || data.start_with?("!<thin>\n")
        add_archive(Archive.new(path, data), whole)
      elsif data.start_with?("\x7fELF".b)
        add_object(ObjectFile.new(path, data, 0, data.bytesize))
      else
        read_script(path, data, whole)
      end
      drain
    end

    # GROUP ( a b ) and INPUT ( a b ), what libm.a and libc.so are; AS_NEEDED's files are shared libraries
    def read_script(path, text, whole)
      text = text.gsub(%r{/\*.*?\*/}m, " ").gsub(/AS_NEEDED\s*\([^)]*\)/, " ").gsub(/OUTPUT_FORMAT\s*\([^)]*\)/, " ")
      rest = text.gsub(/(GROUP|INPUT)\s*\(([^)]*)\)/) do
        $2.split.each do |f|
          if f.start_with?("-l") then read_file(find_library(f[2..]), whole)
          elsif File.file?(f) then read_file(f, whole)
          else read_file(File.join(File.dirname(path), f), whole)
          end
        end
        " "
      end
      raise Error, "#{path}: neither an object, an archive nor a script of GROUP and INPUT" unless rest.strip.empty?
    end

    def add_archive(archive, whole)
      if whole
        archive.each_member { |at| @loads << [archive, at] }
        return
      end
      archive.each_name do |name, at|
        s = global(name)
        next unless s.kind == UNDEF
        if s.weak_ref
          s.kind = LAZY
          s.archive = archive
          s.member = at
        else
          @loads << [archive, at]
        end
      end
    end

    def drain
      until @loads.empty?
        archive, at = @loads.shift
        obj = archive.member(at)
        add_object(obj) unless obj.nil?
      end
    end

    # A reference to a global: an archive's member that defines it is read, but not for a weak reference.
    def reference(s, weak)
      return if weak
      s.weak_ref = false
      @loads << [s.archive, s.member] if s.kind == LAZY
    end

    def add_object(obj)
      $stderr.puts obj.name if @o.trace
      obj.read(@groups)
      @objects << obj
      @o.exec_stack = true if obj.exec_stack
      symtab = obj.symtab
      i = obj.first_global
      while i < obj.nsyms
        w = symtab[3 * i]
        s = global(obj.symbol_name(i))
        obj.symbols[i] = s
        weak = w >> 36 & 15 == 2
        shndx = w >> 48
        other = w >> 40 & 3
        s.other = other if other != 0 && (s.other == 0 || other < s.other)
        section = shndx == 0 || shndx >= 0xff00 ? nil : obj.sections[shndx]
        if shndx == 0 || (shndx < 0xff00 && (section.nil? || !section.live)) # (a dropped group's: the kept one defines it)
          reference(s, weak)
        else
          raise Error, "#{obj.name}: symbol #{s.name} in section #{shndx}" if shndx >= 0xff00 && shndx != SHN_ABS && shndx != SHN_COMMON
          define(s, obj, shndx == SHN_COMMON ? COMMON : weak ? WEAK : STRONG, section, symtab[3 * i + 1], symtab[3 * i + 2], w >> 32 & 15)
        end
        i += 1
      end
    end

    def define(s, obj, kind, section, value, size, type)
      if s.kind == STRONG && kind == STRONG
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
      s.obj = obj
      s.section = section
      s.value = value
      s.size = size
      s.type = type
    end

    def make_common
      @globals.each_value do |s|
        next unless s.kind == COMMON
        tls = s.type == STT_TLS
        s.section = Section.new(s.obj, tls ? ".tbss" : ".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE | (tls ? SHF_TLS : 0), s.size, s.value, 0)
        s.obj.sections << s.section
        s.value = 0
        s.kind = STRONG
      end
    end

    # ---- the output sections

    # Read-only data, code, what is read-only after the start (RELRO), then data; .bss last, and what is not loaded after it.
    def rank(name, type, flags)
      return 90 if flags & SHF_ALLOC == 0
      if flags & SHF_EXEC != 0
        raise Error, "section #{name} is writable and executable" if flags & SHF_WRITE != 0
        return { ".init" => 20, ".plt" => 21, ".text" => 22, ".fini" => 24 }[name] || 23
      end
      if flags & SHF_WRITE == 0
        return 1 if type == SHT_NOTE
        return { ".rela.plt" => 2, ".rodata" => 10, ".eh_frame_hdr" => 12, ".eh_frame" => 13 }[name] || 11
      end
      return type == SHT_NOBITS ? 31 : 30 if flags & SHF_TLS != 0
      return 38 + (type == SHT_NOBITS ? 12 : 0) if name == ".got" # (its rank, and no .got of NOBITS)
      r = { ".preinit_array" => 32, ".init_array" => 33, ".fini_array" => 34, ".ctors" => 35, ".dtors" => 36, ".data.rel.ro" => 37 }[name]
      return r unless r.nil?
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
        raise Error, "section #{name} is loaded in one file and not in another"
      elsif out.flags | flags & 0x407 != out.flags || (out.type == SHT_NOBITS && type != SHT_NOBITS)
        out.flags |= flags & 0x407
        out.type = type if out.type == SHT_NOBITS
        out.rank = rank(name, out.type, out.flags)
      end
      out
    end

    def add_input(s)
      s.out = out_section(Nfld.out_name(s.name), s.type == SHT_UNWIND ? SHT_PROGBITS : s.type, s.flags)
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
      eh = @by_name[".eh_frame"]
      @eh_sections = eh.nil? ? [] : eh.inputs
      @eh_sections.each { |s| split_eh_frame(s) }
    end

    # The relocations of a section, three words each: the offset, the type and symbol, the addend. They are not kept: a large
    # link's would fill the memory.
    def relocations(s)
      return [] if s.rela.nil?
      s.obj.data.byteslice(s.rela[0], s.rela[1]).unpack("q<*")
    end

    # .eh_frame's records: an FDE of a function that was dropped with its group goes, and the rest close up.
    def split_eh_frame(s)
      data = s.obj.data
      rels = relocations(s)
      records = []
      at_pos = {}
      pos = 0
      r = 0
      to = 0
      while pos + 4 <= s.size
        size = data.byteslice(s.pos + pos, 4).unpack1("V")
        raise Error, "#{s.obj.name}: 64-bit .eh_frame record" if size == 0xffffffff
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
          if id != 0 && rec.rel_from < r && s.obj.symbol(rels[rec.rel_from + 1] >> 32).kind >= WEAK
            rec.live = true
            rec.cie.live = true
          end
        end
        records << rec
        pos += rec.size
      end
      records.each do |rec|
        next unless rec.live
        rec.new_pos = to
        to += rec.size
      end
      s.records = records
      s.size = to
      s.align = 1 # (the files' records follow each other: four zero bytes between two files would be the end of the list)
    end

    # ---- what the relocations need

    # The types whose value is a GOT slot's address. A GOTPCRELX load or call is turned into one of the address itself.
    def scan
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || s.out.nil? || s.rela.nil? || s.flags & SHF_ALLOC == 0
          rels = relocations(s)
          i = 1
          n = rels.size
          while i < n
            info = rels[i]
            type = info & 0xffffffff
            sym = obj.symbol(info >> 32)
            scan_one(obj, s, rels[i - 1], type, sym) if sym.type == STT_IFUNC || sym.kind < WEAK || type > 8
            i += type == 19 || type == 20 ? 6 : 3 # (with the call of __tls_get_addr after it, which goes)
          end
        end
      end
    end

    def scan_one(obj, s, at, type, sym)
      if sym.kind < WEAK
        linker = linker_symbol?(sym)
        if !linker && !sym.weak_ref && s.records.nil?
          what = sym.name.nil? ? "a dropped section of the file" : sym.name
          error("undefined symbol #{what}, used in #{obj.name}(#{s.name})") unless type == 0
          return
        end
      end
      if sym.type == STT_IFUNC && sym.kind >= WEAK && sym.plt < 0
        sym.plt = @iplt.size
        @iplt << sym
      end
      case type
      when 9 then need_got(sym)
      when 41, 42 then need_got(sym) if relax_got(obj.data, s.pos + at, type, sym).nil?
      when 22 then need_gottp(sym) if relax_gottp(obj.data, s.pos + at).nil?
      end
    end

    def need_got(sym)
      return if sym.got >= 0
      sym.got = @got.size
      @got << [sym, :addr]
    end

    def need_gottp(sym)
      return if sym.gottp >= 0
      sym.gottp = @got.size
      @got << [sym, :tpoff]
    end

    # The bytes at -2 and -1 of a load or a call through the GOT that needs no GOT (the address is known and within 2 GiB): what they
    # become. nil: the slot is needed. An undefined weak symbol keeps its slot: its address is 0, which no lea makes.
    def relax_got(data, at, type, sym)
      return nil if sym.kind < WEAK && !linker_symbol?(sym)
      return nil if sym.kind >= WEAK && sym.section.nil? && !sym.linker # (an absolute value)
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
                        _edata edata _end end _etext etext __etext __GNU_EH_FRAME_HDR].to_h { |n| [n, true] }.freeze

    def linker_symbol?(sym)
      return false if sym.name.nil?
      return true if LINKER_SYMBOLS.key?(sym.name)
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
      @got_section = own(".got", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 8 * (@got.size + @iplt.size), 8) if @got.size + @iplt.size > 0
      unless @iplt.empty?
        @iplt_section = own(".plt", SHT_PROGBITS, SHF_ALLOC | SHF_EXEC, 16 * @iplt.size, 16)
        @rela_section = own(".rela.plt", SHT_RELA, SHF_ALLOC, 24 * @iplt.size, 8)
        @rela_section.out.entsize = 24
      end
      return unless @o.eh_hdr && !@eh_sections.empty?
      count = @eh_sections.sum { |s| s.records.count { |r| r.live && !r.cie.nil? } }
      @hdr_section = own(".eh_frame_hdr", SHT_PROGBITS, SHF_ALLOC, 12 + 8 * count, 4)
    end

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
      loaded = @outs.select { |out| out.flags & SHF_ALLOC != 0 }
      @segments = []
      phnum = 3 + 1 + (tls.empty? ? 0 : 1) + 1 + (@hdr_section.nil? ? 0 : 1) + loaded.count { |out| out.type == SHT_NOTE }
      pos = 64 + 56 * phnum
      addr = BASE + pos
      @segments << [4, 0, BASE, pos, pos] # flags, file position, address, bytes in the file, bytes in memory
      kind = 0
      relro = false
      relro_start = nil
      relro_end = nil
      loaded.each do |out|
        if segment(out) != kind || (relro && !relro?(out))
          if segment(out) == kind # (the end of what is read-only after the start: a page's)
            relro_end = Nfld.align(addr, PAGE)
            pos += relro_end - addr
            addr = relro_end
          else
            kind = segment(out)
            addr = Nfld.align(addr, PAGE)
            pos = Nfld.align(pos, PAGE)
            @segments << [[4, 5, 6][kind], pos, addr, 0, 0]
          end
          relro = false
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
        seg[4] = relro_end - seg[2] if relro_end - seg[2] > seg[4]
      end
      @end = addr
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
        out.inputs.each { |s| s.addr += out.addr }
      end
      @file_end = pos
      raise Error, "the program is larger than 2 GiB" if @end >= 0x7fffffff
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
      set.("__ehdr_start", BASE)
      set.("__executable_start", BASE)
      { "__rela_iplt" => ".rela.plt", "__preinit_array" => ".preinit_array", "__init_array" => ".init_array",
        "__fini_array" => ".fini_array" }.each do |sym, name|
        out = find.(name)
        set.("#{sym}_start", out.nil? ? BASE : out.addr)
        set.("#{sym}_end", out.nil? ? BASE : out.addr + out.size)
      end
      got = find.(".got")
      @got_base = got.nil? ? @end : got.addr
      set.("_GLOBAL_OFFSET_TABLE_", @got_base)
      bss = @outs.find { |out| out.rank >= 50 && out.rank < 90 }
      data_end = bss.nil? ? @end : bss.addr
      %w[__bss_start _edata edata].each { |n| set.(n, data_end) }
      %w[_end end].each { |n| set.(n, @end) }
      code = @outs.select { |out| out.flags & SHF_EXEC != 0 }.last
      %w[_etext etext __etext].each { |n| set.(n, code.nil? ? BASE : code.addr + code.size) }
      set.("__GNU_EH_FRAME_HDR", @hdr_section.nil? ? 0 : @hdr_section.addr)
      @globals.each_value do |s|
        next if s.kind >= WEAK
        name = boundary(s.name)
        out = name.nil? ? nil : find.(name)
        set.(s.name, s.name.start_with?("__start_") ? out.addr : out.addr + out.size) unless out.nil?
      end
      start = @globals[@o.entry]
      error("undefined symbol #{@o.entry}: the program has no entry") if start.kind < WEAK
      @globals.each_value do |s| # (-u: a name no relocation uses may stay undefined)
        error("undefined symbol #{s.name} (-u)") if s.kind < WEAK && @o.undefined.include?(s.name)
      end
    end

    # A symbol's address: an IFUNC's is its PLT entry, the one address the program has for it.
    def address(sym)
      return @iplt_section.addr + 16 * sym.plt if sym.plt >= 0
      return 0 if sym.kind < WEAK
      sym.section.nil? ? sym.value : sym.section.addr + sym.value
    end

    # ---- the output

    def write
      out = "\0".b * @file_end
      @outs.each do |o|
        next if o.type == SHT_NOBITS
        o.inputs.each do |s|
          next if s.obj.nil? || s.type == SHT_NOBITS || s.size == 0
          base = o.pos + s.addr - o.addr
          if s.records.nil?
            out[base, s.size] = s.obj.data.byteslice(s.pos, s.size)
            relocate(out, base, s) unless s.rela.nil?
          else
            write_eh_frame(out, base, s)
          end
        end
      end
      check
      write_own(out)
      write_headers(out)
      File.delete(@o.out) if File.exist?(@o.out)
      File.binwrite(@o.out, out)
      File.chmod(0o755, @o.out)
    end

    def put32(out, at, v)
      out.setbyte(at, v & 255)
      out.setbyte(at + 1, v >> 8 & 255)
      out.setbyte(at + 2, v >> 16 & 255)
      out.setbyte(at + 3, v >> 24 & 255)
    end

    def put64(out, at, v)
      put32(out, at, v & 0xffffffff)
      put32(out, at + 4, v >> 32 & 0xffffffff)
    end

    def put_bytes(out, at, bytes) = bytes.each_with_index { |b, i| out.setbyte(at + i, b) unless b.nil? }

    def fits(v, low, high, obj, s, sym, type)
      return if v >= low && v <= high
      error("#{obj.name}(#{s.name}): relocation #{type} against #{sym.name || "a local symbol"} does not fit (0x#{v.to_s(16)})")
    end

    # Applies s's relocations to its copy at out[base]
    def relocate(out, base, s)
      obj = s.obj
      rels = relocations(s)
      alloc = s.flags & SHF_ALLOC != 0
      delta = base - s.addr
      n = rels.size
      i = 0
      while i < n
        off = rels[i]
        info = rels[i + 1]
        addend = rels[i + 2]
        type = info & 0xffffffff
        sym = obj.symbol(info >> 32)
        place = s.addr + off
        if type == 2 || type == 4
          to = sym.section
          v = (to.nil? || sym.plt >= 0 || sym.kind < WEAK ? address(sym) : to.addr + sym.value) + addend - place
          fits(v, -0x80000000, 0x7fffffff, obj, s, sym, type) if v < -0x80000000 || v > 0x7fffffff
          put32(out, place + delta, v)
        elsif !alloc && sym.kind < WEAK # (debug information about a dropped function: its lists end at two zeros)
          v = s.name == ".debug_ranges" || s.name == ".debug_loc" ? 1 : 0
          type == 1 ? put64(out, base + off, v) : type == 0 || put32(out, base + off, v)
        elsif type == 1
          put64(out, place + delta, address(sym) + addend)
        elsif type != 0
          i += 3 * apply(out, place + delta, place, type, sym, addend, s, alloc)
        end
        i += 3
      end
    end

    def tpoff(sym) = sym.kind < WEAK ? 0 : address(sym) - @tls_end

    # One of the rarer relocations, for the word at out[at]; gives how many relocations after it were part of the same sequence.
    def apply(out, at, place, type, sym, addend, s, alloc)
      obj = s.obj
      case type
      when 10 # R_X86_64_32
        v = address(sym) + addend
        fits(v, 0, 0xffffffff, obj, s, sym, type)
        put32(out, at, v)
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
        put32(out, at, (alloc ? tpoff(sym) : address(sym) - @tls_start) + addend)
      when 22 # GOTTPOFF
        op = relax_gottp(out, at)
        if op.nil?
          put32(out, at, got_slot(sym.gottp) + addend - place)
        else
          put_bytes(out, at - 3, op)
          put32(out, at, tpoff(sym) + addend + 4)
        end
      when 19 # TLSGD: data16 lea foo@tlsgd(%rip), %rdi; ... call __tls_get_addr -> mov %fs:0, %rax; lea foo@tpoff(%rax), %rax
        unless out.byteslice(at - 4, 4) == "\x66\x48\x8d\x3d".b
          raise Error, "#{obj.name}(#{s.name}): a TLSGD sequence nfld does not know"
        end
        put_bytes(out, at - 4, [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, 0x48, 0x8d, 0x80])
        put32(out, at + 8, tpoff(sym) + addend + 4)
        return 1
      when 20 # TLSLD: lea foo@tlsld(%rip), %rdi; call __tls_get_addr -> mov %fs:0, %rax
        call = out.getbyte(at + 4)
        unless out.byteslice(at - 3, 3) == "\x48\x8d\x3d".b && (call == 0xe8 || call == 0xff)
          raise Error, "#{obj.name}(#{s.name}): a TLSLD sequence nfld does not know"
        end
        put_bytes(out, at - 3, [0x66] * (call == 0xe8 ? 3 : 4) + [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0])
        return 1
      else
        raise Error, "#{obj.name}(#{s.name}): relocation type #{type} is not supported"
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
          v = address(sym) + rels[i + 2]
          case rels[i + 1] & 0xffffffff
          when 0 then nil
          when 1 then put64(out, at + off, v)
          when 2, 4 then put32(out, at + off, v - place)
          when 10, 11 then put32(out, at + off, v)
          when 24 then put64(out, at + off, v - place)
          else raise Error, "#{s.obj.name}(.eh_frame): relocation type #{rels[i + 1] & 0xffffffff}"
          end
          i += 3
        end
      end
    end

    def write_own(out)
      @got.each_with_index do |(sym, what), i|
        put64(out, file_pos(@got_section) + 8 * i, what == :addr ? address(sym) : tpoff(sym))
      end
      @iplt.each_with_index do |sym, i|
        slot = got_slot(@got.size + i)
        entry = file_pos(@iplt_section) + 16 * i
        put_bytes(out, entry, [0xff, 0x25, 0, 0, 0, 0, 0x66, 0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0, 0x90]) # jmp *slot(%rip); nops
        put32(out, entry + 2, slot - (@iplt_section.addr + 16 * i + 6))
        resolver = sym.section.nil? ? sym.value : sym.section.addr + sym.value
        out[file_pos(@rela_section) + 24 * i, 24] = [slot, 37, resolver].pack("Q<Q<Q<") # (R_X86_64_IRELATIVE)
      end
      write_eh_hdr(out) unless @hdr_section.nil?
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
      put32(out, at + 4, @by_name[".eh_frame"].addr - hdr - 4)
      put32(out, at + 8, rows.size)
      out[at + 12, 8 * rows.size] = rows.flat_map { |pc, fde| [pc - hdr & 0xffffffff, fde - hdr & 0xffffffff] }.pack("V*")
    end

    def write_headers(out)
      shstr = "\0".b
      names = @outs.map { |o| add_string(shstr, o.name) }
      tables = []
      if @o.strip < 2
        symtab, strtab, locals = symbol_table
        pos = Nfld.align(out.bytesize, 8)
        out << "\0".b * (pos - out.bytesize) << symtab
        tables << [add_string(shstr, ".symtab"), 2, pos, symtab.bytesize, @outs.size + 2, locals, 8, 24]
        tables << [add_string(shstr, ".strtab"), 3, out.bytesize, strtab.bytesize, 0, 0, 1, 0]
        out << strtab
      end
      name = add_string(shstr, ".shstrtab")
      tables << [name, 3, out.bytesize, shstr.bytesize, 0, 0, 1, 0]
      out << shstr
      shoff = Nfld.align(out.bytesize, 8)
      out << "\0".b * (shoff - out.bytesize) << "\0".b * 64
      @outs.each_with_index do |o, i|
        out << [names[i], o.type, o.flags, o.addr, o.pos, o.size, 0, 0, o.align, o.entsize].pack("VVQ<Q<Q<Q<VVQ<Q<")
      end
      tables.each { |n, type, pos, size, link, info, align, ent| out << [n, type, 0, 0, pos, size, link, info, align, ent].pack("VVQ<Q<Q<Q<VVQ<Q<") }
      shnum = 1 + @outs.size + tables.size
      out[0, 64] = "\x7fELF\x02\x01\x01".b + "\0".b * 9 +
                   [2, 62, 1, address(@globals[@o.entry]), 64, shoff, 0, 64, 56, @phnum, 64, shnum, shnum - 1].pack("vvVQ<Q<Q<Vvvvvvv")
      heads = program_headers
      out[64, heads.bytesize] = heads
    end

    def add_string(table, s)
      at = table.bytesize
      table << s << "\0"
      at
    end

    def program_headers
      heads = "".b
      ph = lambda do |type, flags, pos, addr, filesz, memsz, align|
        heads << [type, flags, pos, addr, addr, filesz, memsz, align].pack("VVQ<Q<Q<Q<Q<Q<")
      end
      @segments.each { |flags, pos, addr, filesz, memsz| ph.(1, flags, pos, addr, filesz, memsz, PAGE) }
      (3 - @segments.size).times { ph.(0, 0, 0, 0, 0, 0, 0) }
      @outs.each { |o| ph.(4, 4, o.pos, o.addr, o.size, o.size, o.align) if o.type == SHT_NOTE && o.flags & SHF_ALLOC != 0 }
      unless @tls.nil?
        filesz = @tls.sum { |o| o.type == SHT_NOBITS ? 0 : o.size }
        ph.(7, 4, @tls[0].pos, @tls_start, filesz, @tls_size, @tls_align)
      end
      ph.(0x6474e550, 4, file_pos(@hdr_section), @hdr_section.addr, @hdr_section.size, @hdr_section.size, 4) unless @hdr_section.nil?
      ph.(0x6474e551, @o.exec_stack ? 7 : 6, 0, 0, 0, 0, 16) # (PT_GNU_STACK)
      if @relro
        first = @outs.find { |o| relro?(o) }
        size = @relro[1] - @relro[0]
        ph.(0x6474e552, 4, first.pos, @relro[0], size, size, 1)
      else
        ph.(0, 0, 0, 0, 0, 0, 0)
      end
      raise Error, "internal: #{heads.bytesize / 56} program headers, not #{@phnum}" if heads.bytesize != 56 * @phnum
      heads
    end

    # The output's symbols: each file's own (not a section's, nor a compiler's .L label), then the globals.
    def symbol_table
      strtab = "\0".b
      words = [0, 0, 0, 0, 0, 0] # (32-bit ones, six a symbol)
      @objects.each do |obj|
        i = 1
        while i < obj.first_global
          w = obj.symtab[3 * i]
          type = w >> 32 & 15
          if type != STT_SECTION
            sym = obj.symbol(i)
            if type == STT_FILE || (sym.kind >= WEAK && (sym.section.nil? || !sym.section.out.nil?))
              name = obj.symbol_name(i)
              add_symbol(words, strtab, name, sym, w >> 32 & 255, 0) unless name.empty? || name.start_with?(".L")
            end
          end
          i += 1
        end
      end
      locals = words.size / 6
      @globals.each_value do |sym|
        next if sym.kind < WEAK && sym.kind != UNDEF
        next if sym.kind == UNDEF && !sym.weak_ref
        add_symbol(words, strtab, sym.name, sym, (sym.kind == STRONG ? 1 : 2) << 4 | sym.type, sym.other)
      end
      [words.pack("V*"), strtab, locals]
    end

    def add_symbol(words, strtab, name, sym, info, other)
      if info & 15 == STT_FILE || (sym.kind >= WEAK && sym.section.nil?)
        shndx = SHN_ABS
        value = sym.value
      elsif sym.kind < WEAK
        shndx = 0
        value = 0
      else
        shndx = sym.section.out.index
        value = sym.section.addr + sym.value - (info & 15 == STT_TLS ? @tls_start : 0)
      end
      words << add_string(strtab, name) << (info | other << 8 | shndx << 16) << (value & 0xffffffff) << (value >> 32 & 0xffffffff) <<
        (sym.size & 0xffffffff) << (sym.size >> 32)
    end
  end

  def self.main(argv)
    if argv == ["--version"] || argv == ["-v"] || argv == ["-V"]
      puts "nfld (nfcxx) static x86-64 ELF linker; takes GNU ld's options"
      return 0
    end
    options = parse(argv)
    raise Error, "no input files" if options.inputs.none? { |kind, _| kind != :whole }
    Linker.new(options).link
    0
  rescue Error, SystemCallError => e
    $stderr.puts "nfld: #{e.message}"
    1
  end
end

exit Nfld.main(ARGV) if $PROGRAM_NAME == __FILE__
