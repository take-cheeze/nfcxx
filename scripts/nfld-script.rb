# nfld's linker scripts (-T FILE; docs/notes/nfld.md): Script reads the text, and Scripted, which ScriptLinker and Aarch64ScriptLinker
# are a machine's linker with, lays the output out as it says.
#
# The order of the work is Linker#link's. Which statement takes which input section is known once the inputs are read
# (take_sections); the addresses come from walking the statements (walk) again and again until nothing moves, as an expression
# may name what comes later (SIZEOF(.data), a symbol, SIZEOF_HEADERS). That is done twice: before the relocations are looked at,
# for which names are addresses that move with the program, and when the linker's own sections have their sizes.
#
# What an expression means is GNU ld's (ldexp.c): a value is a plain number or relative to a section, and a number assigned in
# an output section's braces is an offset there. What nfld does not know in a script is Unsupported, never skipped.

module Nfld
  class Assign
    attr_reader :name, :value, :provide, :hidden
    attr_accessor :wanted, :uses # (uses: the names a PROVIDE's expression has, which count when it does)

    def initialize(name, value, provide, hidden)
      @uses = []
      @name = name
      @value = value
      @provide = provide
      @hidden = hidden
      @wanted = !provide # (a PROVIDE that nothing needs does nothing)
    end
  end

  class Check # ASSERT
    attr_reader :value, :text

    def initialize(value, text)
      @value = value
      @text = text
    end
  end

  class Bytes # BYTE ... QUAD, ASCIZ
    attr_reader :value, :section

    def initialize(size, value, text)
      @value = value
      @section = Section.new(nil, "*data*", SHT_PROGBITS, SHF_ALLOC, size, 1, 0)
      @section.data = text || "\0".b * size
    end
  end

  class Fill
    attr_reader :value

    def initialize(value)
      @value = value
    end
  end

  # A pattern of file or section names
  class Glob
    attr_reader :text

    def initialize(text)
      @text = text
      @plain = !text.match?(/[*?\[\\]/)
      @start = !@plain && text.end_with?("*") && !text.byteslice(0, text.bytesize - 1).match?(/[*?\[\\]/) ? text.byteslice(0, text.bytesize - 1) : nil
      @re = @plain || !@start.nil? ? nil : regexp(text)
    end

    def plain? = @plain
    def any? = @start == ""

    def match?(name)
      return name == @text if @plain
      return name.start_with?(@start) unless @start.nil?
      @re.match?(name)
    end

    def regexp(text)
      re = "\\A"
      i = 0
      while i < text.size
        c = text[i]
        stop = c == "[" ? text.index("]", i + 2) : nil
        if !stop.nil?
          re += "[" + text[i + 1...stop].sub(/\A[!^]/, "^") + "]"
          i = stop
        elsif c == "\\" && i + 1 < text.size
          i += 1
          re += Regexp.escape(text[i])
        else
          re += c == "*" ? ".*" : c == "?" ? "." : Regexp.escape(c)
        end
        i += 1
      end
      Regexp.new(re + "\\z", Regexp::MULTILINE)
    end
  end

  # An input file's name in a script: FILE, ARCHIVE:MEMBER, ARCHIVE: or :FILE (one in no archive)
  class FilePattern
    attr_reader :text

    def initialize(text)
      @text = text
      at = text.index(":")
      @archive = at.nil? || at == 0 ? nil : Glob.new(text[0...at])
      @alone = at == 0
      name = at.nil? ? text : text[at + 1..]
      @file = Glob.new(name.empty? ? "*" : name)
      @split = !at.nil?
    end

    def any? = !@split && @file.any?
    def plain? = !@split && @file.plain?

    def match?(obj)
      return any? if obj.nil? # (the linker's own section)
      return @file.match?(obj.script_name) unless @split
      return obj.archive.nil? && @file.match?(obj.script_name) if @alone
      !obj.archive.nil? && @archive.match?(obj.script_archive) && @file.match?(obj.script_name)
    end
  end

  class NamePattern
    attr_reader :glob, :excluded, :sort

    def initialize(glob, excluded, sort)
      @glob = glob
      @excluded = excluded
      @sort = sort
    end
  end

  # FILE(SECTIONS): list has the input sections it took
  class Inputs
    attr_reader :file, :excluded, :names, :keep, :sort_files
    attr_accessor :list, :taken

    def initialize(file, excluded, names, keep, sort_files)
      @file = file
      @excluded = excluded
      @names = names
      @keep = keep
      @sort_files = sort_files
      @list = []
      @taken = [] # (with --gc-sections, before what nothing uses goes): [section, the name's place in names]
    end
  end

  # A statement that describes an output section
  class OutputStatement
    attr_reader :name, :parts
    attr_accessor :address, :type, :lma, :align, :align_input, :subalign, :only, :region, :lma_region, :phdrs, :fill, :out, :orphan,
                  :addr, :load_addr, :size, :kept, :forced, :named, :off, :anchor, :own, :alignment, :last_region

    def initialize(name)
      @name = name
      @parts = []
      @address = nil
      @type = nil        # NOLOAD, INFO, ...
      @lma = nil         # AT(...)
      @align = nil
      @align_input = false
      @subalign = nil
      @only = nil        # ONLY_IF_RO, ONLY_IF_RW
      @region = nil
      @lma_region = nil
      @phdrs = nil
      @fill = nil
      @out = nil
      @orphan = false
      @addr = 0
      @load_addr = 0
      @size = 0
      @kept = false      # (it goes to the output)
      @forced = false    # (even when it is empty: . is assigned in it)
      @named = false     # (a symbol is assigned in it)
      @off = false       # (an ONLY_IF_RO that is not)
      @anchor = nil      # what the symbols assigned in it are relative to
      @own = false       # (it has a section of the linker's own)
      @alignment = 1
    end

    def discard? = @name == "/DISCARD/"
  end

  class Region
    attr_reader :name, :flags, :origin, :length
    attr_accessor :start, :size, :current, :last

    def initialize(name, flags, origin, length)
      @name = name
      @flags = flags
      @origin = origin
      @length = length
      @start = 0
      @size = 0
      @current = 0
      @last = nil       # the statement whose load address the next one goes on from
    end
  end

  class Phdr
    attr_reader :name, :type, :file_header, :headers, :at, :flags
    attr_accessor :sections

    def initialize(name, type, file_header, headers, at, flags)
      @name = name
      @type = type
      @file_header = file_header
      @headers = headers
      @at = at
      @flags = flags
      @sections = []
    end
  end

  # What a script says. An expression is an array: [:num, n], [:name, text], [:dot], [:neg, e], [:add, a, b], [:call, name, args].
  class Script
    attr_reader :statements, :regions, :phdrs, :entry, :externs, :files, :paths, :inserts, :versions, :references, :read_paths

    # What OUTPUT_FORMAT, TARGET and OUTPUT_ARCH may say
    FORMATS = { X86_64 => %w[elf64-x86-64], AARCH64 => %w[elf64-littleaarch64 elf64-aarch64],
                RISCV => %w[elf64-littleriscv elf32-littleriscv] }.freeze
    ARCHITECTURES = { X86_64 => %w[i386:x86-64 x86_64 i386:x86-64:intel], AARCH64 => %w[aarch64], RISCV => %w[riscv riscv:rv64 riscv:rv32] }.freeze

    def initialize(paths, machine)
      @read_paths = [] # (the files the script was read from)
      @search = paths
      @formats = FORMATS[machine] || FORMATS[X86_64]
      @architectures = ARCHITECTURES[machine] || ARCHITECTURES[X86_64]
      @statements = []
      @regions = {}
      @phdrs = nil
      @entry = nil
      @externs = []
      @files = []      # INPUT and GROUP: [as needed, name, the script given to -T]
      @paths = []      # SEARCH_DIR
      @inserts = []    # [the statements, :after or :before, a section's name]
      @versions = []   # VERSION's texts
      @references = [] # the names its assignments use
      @noting = true
      @depth = 0
      @by_name = {}
      @previous = nil
    end

    def read(path)
      found = path
      found = @search.map { |d| File.join(d, path) }.find { |f| File.file?(f) } unless File.file?(path)
      raise Error, "cannot open linker script #{path}" if found.nil?
      @from = path
      @read_paths << found
      read_text(found, File.binread(found)) # (bytes: a comment may be in any encoding)
    end

    def read_text(path, text)
      saved = [@path, @text, @at, @size]
      open_text(path, text)
      raise Unsupported, "#{path}: a character that is not ASCII" unless @text.ascii_only? # (comments, which are gone, may have them)
      commands
      @path, @text, @at, @size = saved
    end

    def open_text(path, text)
      @path = path
      @text = text.gsub(%r{/\*.*?\*/}m) { |c| c.gsub(/[^\n]/, " ") }.gsub(/^[ \t]*#[^\n]*/, "")
      @at = 0
      @size = @text.bytesize
    end

    # ---- words

    def fail_at(what)
      raise Error, "#{@path}:#{@text.byteslice(0, @at).count("\n") + 1}: #{what}"
    end

    def unknown(what)
      raise Unsupported, "#{@path}:#{@text.byteslice(0, @at).count("\n") + 1}: #{what}: not supported"
    end

    def skip
      while @at < @size
        c = @text.getbyte(@at)
        break unless c == 32 || (c >= 9 && c <= 13)
        @at += 1
      end
    end

    # The next character that is no white space, "" at the end
    def peek
      skip
      @text.byteslice(@at, 1) || ""
    end

    def ahead?(word)
      skip
      @text.byteslice(@at, word.bytesize) == word
    end

    def take?(word)
      return false unless ahead?(word)
      @at += word.bytesize
      true
    end

    def take(word)
      take?(word) || fail_at("#{word} is missing before #{@text.byteslice(@at, 20).to_s.inspect}")
    end

    def symbol_byte?(c) = (c >= 97 && c <= 122) || (c >= 65 && c <= 90) || (c >= 48 && c <= 57) || c == 95 || c == 46 || c == 36

    # A symbol's name, or "" when there is none
    def symbol
      skip
      return quoted if @text.getbyte(@at) == 34
      from = @at
      @at += 1 while @at < @size && symbol_byte?(@text.getbyte(@at))
      @text.byteslice(from, @at - from)
    end

    def quoted
      stop = @text.byteindex("\"", @at + 1) || fail_at("a string without its end")
      word = @text.byteslice(@at + 1, stop - @at - 1)
      @at = stop + 1
      word
    end

    # What a section, a file or a pattern is called: up to white space or one of ( ) { } ; , (and : or = when stops has it)
    def word(stops = "")
      skip
      return quoted if @text.getbyte(@at) == 34
      from = @at
      while @at < @size
        c = @text.byteslice(@at, 1)
        break if " \t\r\n(){};,\"".include?(c) || stops.include?(c)
        if c == "[" # (a set of characters: it may have any)
          stop = @text.byteindex("]", @at + 1)
          @at = stop unless stop.nil?
        end
        @at += 1
      end
      @text.byteslice(from, @at - from)
    end

    # Whether KEYWORD ( comes next; both are taken then
    def call?(keyword)
      return false unless ahead?(keyword)
      from = @at
      @at += keyword.bytesize
      return true if take?("(")
      @at = from
      false
    end

    # ---- commands

    def commands
      until peek == ""
        next if take?(";")
        next if assignment(@statements)
        name = word(":=")
        case name
        when "SECTIONS" then sections
        when "MEMORY" then memory
        when "PHDRS" then program_headers
        when "ENTRY" then @entry = argument
        when "OUTPUT_FORMAT" then formats
        when "OUTPUT_ARCH"
          arch = argument
          unknown("OUTPUT_ARCH(#{arch})") unless @architectures.include?(arch)
        when "TARGET"
          format = argument
          unknown("TARGET(#{format})") unless @formats.include?(format)
        when "SEARCH_DIR" then @paths << argument
        when "INPUT", "GROUP" then input_files(false)
        when "EXTERN"
          take("(")
          until take?(")")
            take?(",") || @externs << symbol
          end
        when "INCLUDE" then include_file { commands }
        when "INSERT" then insert
        when "VERSION" then version
        when "FORCE_COMMON_ALLOCATION", "INHIBIT_COMMON_ALLOCATION", "FORCE_GROUP_ALLOCATION" then nil
        when "LD_FEATURE" then argument
        when "REGION_ALIAS"
          take("(")
          name = word
          take(",")
          of = word
          take(")")
          @regions[name] = @regions[of] || fail_at("no memory region #{of}")
        else unknown(name.empty? ? peek : name)
        end
      end
    end

    def argument
      take("(")
      a = word
      take(")")
      a
    end

    def formats
      take("(")
      name = word
      word while take?(",")
      take(")")
      unknown("OUTPUT_FORMAT(#{name})") unless @formats.include?(name)
    end

    def input_files(as_needed)
      take("(")
      until take?(")")
        next if take?(",")
        name = word
        if name == "AS_NEEDED" then input_files(true)
        elsif name.empty? then fail_at("a ) is missing")
        else @files << [as_needed, name, @from]
        end
      end
    end

    def include_file
      path = word
      found = ([path] + @search.map { |d| File.join(d, path) }).find { |f| File.file?(f) }
      fail_at("cannot open #{path}") if found.nil?
      @depth += 1
      fail_at("INCLUDE within itself") if @depth > 10
      saved = [@path, @text, @at, @size]
      @read_paths << found
      open_text(found, File.binread(found))
      yield
      fail_at("#{peek} is not expected") unless peek == ""
      @path, @text, @at, @size = saved
      @depth -= 1
    end

    def version
      take("{")
      from = @at
      depth = 1
      while depth > 0
        c = @text.getbyte(@at)
        fail_at("a } is missing") if c.nil?
        depth += 1 if c == 123
        depth -= 1 if c == 125
        @at += 1
      end
      @versions << @text.byteslice(from, @at - from - 1)
    end

    def insert
      where = word
      fail_at("INSERT #{where}") unless where == "AFTER" || where == "BEFORE"
      @inserts << [@statements, where == "AFTER" ? :after : :before, word]
      @statements = []
      @by_name = {}
    end

    def memory
      take("{")
      until take?("}")
        next if take?(";")
        if ahead?("INCLUDE ") # (its regions)
          unknown("INCLUDE in MEMORY")
        end
        name = word(":")
        fail_at("a memory region's name is missing") if name.empty?
        flags = ""
        if take?("(")
          flags += word while !take?(")")
        end
        take(":")
        origin = region_value("ORIGIN", "org", "o")
        take(",")
        length = region_value("LENGTH", "len", "l")
        @regions[name] = Region.new(name, flags, origin, length)
      end
    end

    def region_value(*names)
      w = symbol
      fail_at("#{names[0]} is missing") unless names.include?(w)
      take("=")
      expression
    end

    PHDR_TYPES = { "PT_NULL" => 0, "PT_LOAD" => 1, "PT_DYNAMIC" => 2, "PT_INTERP" => 3, "PT_NOTE" => 4, "PT_SHLIB" => 5, "PT_PHDR" => 6,
                   "PT_TLS" => 7, "PT_GNU_EH_FRAME" => 0x6474e550, "PT_GNU_STACK" => 0x6474e551, "PT_GNU_RELRO" => 0x6474e552,
                   "PT_GNU_PROPERTY" => 0x6474e553 }.freeze

    def program_headers
      @phdrs ||= []
      take("{")
      until take?("}")
        name = word
        from = @at
        type = PHDR_TYPES[symbol]
        if type.nil?
          @at = from
          type = constant(expression)
        end
        file_header = false
        headers = false
        at = nil
        flags = nil
        until take?(";")
          case w = symbol
          when "FILEHDR" then file_header = true
          when "PHDRS" then headers = true
          when "AT" then at = parenthesized
          when "FLAGS" then flags = constant(parenthesized)
          else fail_at("#{w.empty? ? peek : w} in PHDRS")
          end
        end
        @phdrs << Phdr.new(name, type, file_header, headers, at, flags)
      end
    end

    def constant(e)
      case e[0]
      when :num then e[1]
      when :or then constant(e[1]) | constant(e[2])
      when :add then constant(e[1]) + constant(e[2])
      when :shl then constant(e[1]) << constant(e[2])
      else unknown("an expression that is no constant here")
      end
    end

    def parenthesized
      take("(")
      e = expression
      take(")")
      e
    end

    OPERATORS = { "=" => nil, "+=" => :add, "-=" => :sub, "*=" => :mul, "/=" => :div, "<<=" => :shl, ">>=" => :shr, "&=" => :and,
                  "|=" => :or, "^=" => :xor }.freeze

    # NAME = EXPRESSION, PROVIDE(...), HIDDEN(...) and ASSERT(...), into the list; false when something else comes
    def assignment(list)
      skip
      if call?("ASSERT")
        list << assertion
        return true
      end
      { "PROVIDE_HIDDEN" => [true, true], "PROVIDE" => [true, false], "HIDDEN" => [false, true] }.each do |keyword, (provide, hidden)|
        next unless call?(keyword)
        list << (assign(provide, hidden) || fail_at("#{keyword} of no assignment"))
        fail_at("#{keyword}(. = ...)") if list.last.name == "."
        take(")")
        return true
      end
      a = assign(false, false)
      return false if a.nil?
      list << a
      true
    end

    def assertion
      e = expression
      take(",")
      text = word
      take(")")
      Check.new(e, text)
    end

    def assign(provide, hidden)
      from = @at
      name = symbol
      op = name.empty? ? nil : %w[<<= >>= += -= *= /= &= |= ^= =].find { |o| ahead?(o) }
      if op.nil? || (op == "=" && @text.getbyte(@at + 1) == 61)
        @at = from
        return nil
      end
      take(op)
      noting = @noting
      references = @references
      @noting = true
      @references = [] if provide
      e = expression
      uses = @references
      @references = references
      @noting = noting
      kind = OPERATORS[op]
      e = [kind, name == "." ? [:dot] : [:name, name], e] unless kind.nil?
      a = Assign.new(name, e, provide, hidden)
      a.uses = uses if provide
      a
    end

    # ---- SECTIONS

    def sections
      take("{")
      until take?("}")
        fail_at("a } is missing") if peek == ""
        section_command
      end
    end

    def section_command
      return if take?(";") || assignment(@statements)
      from = @at
      name = word(":")
      case name
      when "ENTRY" then return @entry = argument
      when "INCLUDE" then return include_file { section_command until peek == "" }
      when "OVERLAY", "" then unknown(name.empty? ? peek : name)
      end
      @at = from if name.empty?
      output_section(name)
    end

    SECTION_TYPES = %w[NOLOAD COPY INFO DSECT OVERLAY READONLY TYPE].freeze

    def output_section(name)
      s = OutputStatement.new(name)
      unless ahead?(":") || section_type(s)
        s.address = expression
        section_type(s)
      end
      take(":")
      loop do
        if call?("AT")
          s.lma = expression
          take(")")
        elsif call?("SUBALIGN")
          s.subalign = expression
          take(")")
        elsif call?("ALIGN")
          s.align = expression
          take(")")
        elsif take?("ALIGN_WITH_INPUT") then s.align_input = true
        elsif take?("ONLY_IF_RO") then s.only = :ro
        elsif take?("ONLY_IF_RW") then s.only = :rw
        else break
        end
      end
      same = @by_name[name]
      first = s
      if !same.nil? && s.only.nil? && same.only.nil? # (more of the same section)
        same.address ||= s.address
        same.type ||= s.type
        same.align ||= s.align
        s = same
      else
        @by_name[name] = s
        @statements << s
      end
      take("{")
      until take?("}")
        fail_at("a } is missing") if peek == ""
        part(s.parts)
      end
      if take?(">")
        s.region = region
      end
      if take?("AT")
        take(">")
        s.lma_region = region
        s.region = s.lma_region if s.region.nil? && s.address.nil?
      end
      before = @statements.reverse.find { |x| x.is_a?(OutputStatement) && !x.equal?(s) }
      if s.lma_region.nil? && s.lma.nil? && s.address.nil? && !s.region.nil? && !before.nil? && s.region.equal?(before.region)
        s.lma_region = before.lma_region # (loaded after it, as it is there)
      end
      phdrs = []
      phdrs << word(":=") while take?(":")
      s.phdrs = phdrs unless phdrs.empty?
      s.fill = fill if take?("=")
      take?(",")
      first
    end

    def region
      name = word(":=")
      @regions[name] || fail_at("no memory region #{name}")
    end

    def section_type(s)
      from = @at
      if take?("(")
        w = symbol
        if SECTION_TYPES.include?(w) && take?(")")
          unknown("(#{w})") if w == "OVERLAY" || w == "TYPE" || w == "READONLY"
          s.type = w
          return true
        end
        unknown("(#{w})") if w == "TYPE" || w == "READONLY"
      end
      @at = from
      false
    end

    # The bytes of a gap: a hexadecimal number's as it is written, else the value's four
    def fill
      skip
      from = @at
      if take?("0x") || take?("0X")
        digits = symbol
        if digits.match?(/\A\h+\z/) && (peek == "" || !"+-*/&|<>?".include?(peek) || ahead?("/DISCARD/"))
          digits = "0#{digits}" if digits.size.odd?
          return [digits].pack("H*")
        end
        @at = from
      end
      [constant(expression) & 0xffffffff].pack("N")
    end

    DATA_SIZES = { "BYTE" => 1, "SHORT" => 2, "LONG" => 4, "QUAD" => 8, "SQUAD" => 8 }.freeze

    # One statement in an output section's braces
    def part(list)
      return if take?(";") || assignment(list)
      DATA_SIZES.each do |keyword, size|
        next unless call?(keyword)
        list << Bytes.new(size, expression, nil)
        take(")")
        return nil
      end
      if call?("ASCIZ") || (ahead?("ASCIZ") && take?("ASCIZ"))
        text = "#{word}\0".b
        take?(")")
        list << Bytes.new(text.bytesize, nil, text)
      elsif call?("FILL")
        list << Fill.new(fill)
        take(")")
      elsif call?("KEEP")
        inputs(list, true)
        take(")")
      elsif call?("SORT_BY_NAME(CONSTRUCTORS)") || take?("SORT(CONSTRUCTORS)") || take?("CONSTRUCTORS") || take?("LINKER_VERSION")
        nil
      elsif take?("INCLUDE ")
        include_file { part(list) until peek == "" }
      else
        inputs(list, false)
      end
      nil
    end

    SORTS = { "SORT" => :name, "SORT_BY_NAME" => :name, "SORT_BY_ALIGNMENT" => :alignment, "SORT_BY_INIT_PRIORITY" => :priority,
              "SORT_NONE" => nil }.freeze

    # FILE, FILE(SECTION ...), with SORT and EXCLUDE_FILE around either
    def inputs(list, keep)
      unknown("INPUT_SECTION_FLAGS") if ahead?("INPUT_SECTION_FLAGS")
      unknown("REVERSE") if ahead?("REVERSE")
      excluded = excluded_files
      sort = sorting
      excluded += excluded_files
      file = word
      take(")") unless sort == :no
      return if file == "CONSTRUCTORS" # (SORT (CONSTRUCTORS))
      unknown("SORT_BY_#{sort.to_s.upcase} of files") unless sort == :no || sort.nil? || sort == :name
      fail_at("#{peek.inspect} is not expected") if file.empty?
      names = []
      if take?("(")
        until take?(")")
          next if take?(",")
          names << name_pattern
        end
        fail_at("no section's name") if names.empty?
      else
        names << NamePattern.new(Glob.new("*"), [], nil)
      end
      list << Inputs.new(FilePattern.new(file), excluded, names, keep, sort == :name)
    end

    # SORT_BY_NAME( and so on: how, or :no
    def sorting
      SORTS.each { |keyword, how| return how if call?(keyword) }
      :no
    end

    def excluded_files
      list = []
      return list unless call?("EXCLUDE_FILE")
      until take?(")")
        next if take?(",")
        w = word
        fail_at("a ) is missing") if w.empty?
        list << FilePattern.new(w)
      end
      list
    end

    def name_pattern
      unknown("REVERSE") if ahead?("REVERSE")
      excluded = excluded_files
      sort = sorting
      if sort == :no
        w = word
        fail_at("#{peek.inspect} is not expected") if w.empty?
        return NamePattern.new(Glob.new(w), excluded, nil)
      end
      second = sorting
      excluded += excluded_files
      w = word
      take(")")
      if second != :no
        take(")")
        sort = { name: { alignment: :name_alignment, name: :name }, alignment: { name: :alignment_name, alignment: :alignment } }.dig(sort, second) ||
               unknown("SORT within SORT")
      end
      NamePattern.new(Glob.new(w), excluded, sort)
    end

    # ---- expressions

    LEVELS = [[["||", :any]], [["&&", :all]], [["|", :or]], [["^", :xor]], [["&", :and]], [["==", :eq], ["!=", :ne]],
              [["<=", :le], [">=", :ge], ["<", :lt], [">", :gt]], [["<<", :shl], [">>", :shr]], [["+", :add], ["-", :sub]],
              [["*", :mul], ["/", :div], ["%", :mod]]].freeze

    def expression
      e = level(0)
      return e unless take?("?")
      yes = expression
      take(":")
      [:if, e, yes, expression]
    end

    def level(n)
      return unary if n == LEVELS.size
      left = level(n + 1)
      loop do
        op = LEVELS[n].find { |text, _| ahead?(text) && !longer?(text) }
        return left if op.nil?
        take(op[0])
        left = [op[1], left, level(n + 1)]
      end
    end

    # Whether the operator is the start of another one: < of <<, & of &&, or an assignment's
    def longer?(text)
      after = @text.byteslice(@at + text.bytesize, 1)
      case text
      when "/" then after == "=" || ahead?("/DISCARD/")
      when "|", "&" then after == text || after == "="
      when "<", ">" then after == text
      when "^", "+", "-", "*", "<<", ">>" then after == "="
      else false
      end
    end

    def unary
      return [:neg, unary] if take?("-")
      return [:not, unary] if take?("!")
      return [:inv, unary] if take?("~")
      return unary if take?("+")
      return parenthesized if ahead?("(")
      return [:name, quoted] if peek == "\""
      w = symbol
      fail_at("#{peek.inspect} in an expression") if w.empty?
      return [:dot] if w == "."
      return [:num, number(w)] if w.getbyte(0) >= 48 && w.getbyte(0) <= 57
      return call(w) if ahead?("(")
      return [:call, w, []] if w == "SIZEOF_HEADERS" || w == "sizeof_headers"
      @references << w if @noting
      [:name, w]
    end

    def number(w)
      scale = { "K" => 1024, "k" => 1024, "M" => 1 << 20, "m" => 1 << 20 }[w[-1]]
      w = w[0...-1] unless scale.nil?
      value = case w
              when /\A0[xX]\h+\z/ then w[2..].hex
              when /\A0[0-7]*\z/ then w.oct
              when /\A\d+\z/ then w.to_i
              else fail_at("#{w} is no number")
              end
      value * (scale || 1)
    end

    # Functions of a section's or a region's name, and of expressions: how many
    OF_NAME = %w[ADDR LOADADDR SIZEOF ALIGNOF ORIGIN LENGTH DEFINED CONSTANT].freeze
    OF_VALUES = { "ABSOLUTE" => [1], "ALIGN" => [1, 2], "BLOCK" => [1], "NEXT" => [1], "MAX" => [2], "MIN" => [2], "LOG2CEIL" => [1],
                  "DATA_SEGMENT_ALIGN" => [2], "DATA_SEGMENT_RELRO_END" => [2], "DATA_SEGMENT_END" => [1] }.freeze

    def call(name)
      take("(")
      if OF_NAME.include?(name)
        args = [word]
      elsif name == "SEGMENT_START"
        args = [word]
        take(",")
        args << expression
      elsif name == "ASSERT"
        a = assertion
        return [:call, name, [a.value, a.text]]
      else
        counts = OF_VALUES[name] || unknown("#{name}()")
        args = [expression]
        args << expression while take?(",")
        fail_at("#{name} of #{args.size} values") unless counts.include?(args.size)
      end
      take(")")
      [:call, name, args]
    end
  end

  # What a name of the script stands for: a number (of: nil), or an address in the statement `of`
  class Known
    attr_reader :value, :of, :pass

    def initialize(value, of, pass)
      @value = value
      @of = of
      @pass = pass
    end
  end

  module Scripted
    # What a value is relative to when it is no section: an address that stays, and one (. outside of the sections) that moves
    # with the program
    FIXED = OutputStatement.new("*absolute*")
    MOVING = OutputStatement.new("*address*")

    def initialize(options)
      super
      @page_mask = @page - 1
      @script = Script.new(options.paths, @machine)
      options.scripts.each { |path| @script.read(path) }
      @script.read_paths.each { |path| @read_files[path] = true }
      unless @script.inserts.empty?
        unless @script.statements.empty? && @script.phdrs.nil?
          raise Unsupported, "#{options.scripts.last}: commands beside those of an INSERT"
        end
        whole = Script.new(options.paths, @machine)
        whole.read_text("the default script", DEFAULT)
        @inserted = true
      end
      @statements = whole.nil? ? @script.statements : whole.statements
      @references = @script.references
      @script.inserts.each { |list, where, name| insert(list, where, name) }
      entry = @script.entry
      options.entry = entry unless entry.nil? || options.entry_given
      options.undefined.concat(@script.externs)
      options.paths.concat(@script.paths)
      @script.versions.each { |text| (options.version_script ||= Names.new).read("VERSION", text) }
      @default_start = options.image_base || (@pic ? 0 : Nfld.align(BASE, @page))
      @sections = @statements.select { |s| s.is_a?(OutputStatement) }
      @sections_by_name = {}
      @sections.each { |s| (@sections_by_name[s.name] ||= []) << s }
      @known = {}      # the script's names
      @assigned = {}   # those that some statement assigns, PROVIDE or not
      @first = {}      # and what an object had for them
      @last_of_kind = {}
      @pass = 0
      @phnum = 0
      @headers_loaded = nil
      @taking = {}
      each_assign { |a| @assigned[a.name] = true if a.name != "." }
      late_defsyms
    end

    # A --defsym after the -T of a name that the script gives a value too is the last statement: what comes before sees the
    # script's value.
    def late_defsyms
      given = {}
      each_assign { |a| given[a.name] = true unless a.provide }
      late, @o.defsyms = @o.defsyms.partition { |name, _, after| after && given.key?(name) }
      return if late.empty?
      text = Script.new([], @machine)
      text.read_text("--defsym", late.map { |name, value, _| "#{name} = #{value};" }.join("\n"))
      @references.concat(text.references)
      @statements.concat(text.statements)
    end

    def insert(list, where, name)
      at = @statements.index { |s| s.is_a?(OutputStatement) && s.name == name }
      raise Error, "INSERT: there is no section #{name}" if at.nil?
      @statements.insert(where == :after ? at + 1 : at, *list)
    end

    def each_assign(&block)
      @statements.each do |s|
        if s.is_a?(Assign) then block.(s)
        elsif s.is_a?(OutputStatement) then s.parts.each { |p| block.(p) if p.is_a?(Assign) }
        end
      end
    end

    # ---- the inputs

    def link
      read_all
      raise Unsupported, "-T with link-time optimization" unless @trees.empty? # (the script has changed the options: no second link)
      make_common
      assign_defsyms
      check
      take_names
      take_sections
      name_versions
      collect_garbage if @o.gc
      assign
      merge_strings if @o.merge
      settle(false)
      scan
      synthesize
      drop_discarded
      layout
      place_islands
      if @riscv
        riscv_relax
        layout # (with the code's new sizes: every statement is walked again)
      end
      define_linker_symbols
      check
      write
      write_map unless @o.map.nil?
    end

    def read_inputs
      @references.uniq.each { |name| reference(global(name), false) unless @assigned.key?(name) }
      super
    end

    # INPUT and GROUP: as if the files stood where the -T does
    def read_script_files(path)
      @script.files.each do |as_needed, name, from|
        next if from != path
        before = @as_needed
        @as_needed = as_needed
        if name.start_with?("-l") then read_file(find_library(name[2..]), false)
        elsif File.file?(name) then read_file(name, false)
        else read_file(find_library(":#{name}"), false)
        end
        @as_needed = before
      end
    end

    def common_name(tls) = tls ? ".tcommon" : "COMMON"

    # With a whole script, only what GNU ld itself makes: _end and its like are the script's to define.
    OWN_NAMES = %w[__ehdr_start _GLOBAL_OFFSET_TABLE_ __GNU_EH_FRAME_HDR _DYNAMIC _TLS_MODULE_BASE_].to_h { |n| [n, true] }.freeze

    def linker_symbol?(sym)
      return false if sym.name.nil?
      return true if @assigned.key?(sym.name)
      return sym.name != "_DYNAMIC" || @dynamic if OWN_NAMES.key?(sym.name)
      name = boundary(sym.name)
      !name.nil? && @by_name.key?(name)
    end

    # Which of the script's assignments count, and that their names are defined
    def take_names
      # which PROVIDEs count: those of a name that something uses, and then those of the names that theirs use
      loop do
        more = false
        each_assign do |a|
          next if !a.provide || a.wanted || a.name == "."
          s = @globals[a.name]
          next if s.nil? ? !@references.include?(a.name) : s.kind >= WEAK
          next if !s.nil? && s.kind != UNDEF && s.weak_ref && !s.wanted && !@references.include?(a.name)
          a.wanted = true
          @references.concat(a.uses)
          more = true
        end
        break unless more
      end
      each_assign do |a|
        next if a.name == "." || !a.wanted
        s = global(a.name)
        @first[a.name] = [s.section, s.value] if s.kind >= WEAK && !s.linked_by_script && !@first.key?(a.name)
        s.kind = STRONG
        s.linked_by_script = true
        s.assigned = true
        s.section = nil
        s.value = 0
        s.size = 0
        s.type = 0
        s.file = nil
        s.version = nil
        s.other = 2 if a.hidden && s.other == 0
      end
      @assigned = {}
      each_assign { |a| @assigned[a.name] = true if a.wanted && a.name != "." }
    end

    def kept_names = super + @references

    # ---- which statement takes a section

    # The statements in order, each with the pattern: what a name matches is looked up once
    def take_sections
      @takers = []
      @sections.each do |s|
        s.parts.each { |p| p.names.each_with_index { |n, i| @takers << [s, p, n, i] } if p.is_a?(Inputs) }
      end
      plain = @takers.map { |_, p, _, _| p.file }.select(&:plain?).map(&:text).uniq
      plain.each do |name|
        raise Unsupported, "#{@o.scripts.last}: the file #{name}, which is not in the command line" if @objects.none? { |o| o.script_name == name }
      end
      @by_section_name = {}
      only_if if @sections.any? { |s| !s.only.nil? }
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !s.live || !taken?(s)
          to, part, _, i = taker(s)
          if to.nil?
            @taking[s] = nil
          elsif to.discard? then drop_section(s)
          else
            part.taken << [s, i]
            @taking[s] = part
          end
        end
        drop_symbols(obj) if @dropped
        @dropped = false
      end
    end

    def drop_section(s)
      return if s.name == ".eh_frame" && s.obj.nil?
      s.live = false
      @dropped = true
    end

    def drop_symbols(obj)
      obj.symbols.each { |sym| drop(sym) if !sym.nil? && !sym.section.nil? && !sym.section.live }
    end

    # What Linker#assign leaves out, but for the .comment sections that are the same
    def taken?(s)
      return true if s.flags & SHF_ALLOC != 0
      return false if @o.strip > 0 && s.name.start_with?(".debug", ".zdebug", ".stab", ".line", ".gdb_index")
      return false if s.name.start_with?(".gnu.warning.")
      return true if s.name != ".comment"
      return false if @comment
      @comment = true
    end

    # ONLY_IF_RO: a statement counts when all that it would take is read-only
    def only_if
      checked = @takers.select { |to, _, _, _| !to.only.nil? }
      writable = {}
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.nil? || !s.live || s.flags & SHF_WRITE == 0
          checked.each { |to, part, name, _| writable[to] = true if takes?(part, name, s) }
        end
      end
      @sections.each { |s| s.off = !s.only.nil? && (s.only == :ro) == writable.key?(s) }
      @takers.reject! { |to, _, _, _| to.off }
    end

    def takes?(part, name, s)
      return false unless name.glob.match?(s.name) && part.file.match?(s.obj)
      part.excluded.none? { |f| !s.obj.nil? && f.match?(s.obj) } && name.excluded.none? { |f| !s.obj.nil? && f.match?(s.obj) }
    end

    def taker(s)
      list = @by_section_name[s.name]
      if list.nil?
        list = @takers.select { |_, _, name, _| name.glob.match?(s.name) }
        @by_section_name[s.name] = list
      end
      list.find { |_, part, name, _| takes?(part, name, s) }
    end

    def root?(s)
      super || (!@taking[s].nil? && @taking[s].keep)
    end

    # ---- the output sections

    def assign
      @outs = []
      @statements.dup.each do |to|
        next unless to.is_a?(OutputStatement)
        to.parts.each do |part|
          next unless part.is_a?(Inputs)
          part.list = sorted(part, part.taken.select { |s, _| s.live })
          part.list.each { |s| join(to, s) }
        end
      end
      @objects.each do |obj|
        obj.sections.each { |s| add_orphan(s) if !s.nil? && s.live && @taking.key?(s) && @taking[s].nil? }
      end
      @eh_sections = []
      @sections.each do |to|
        to.parts.each do |part|
          next unless part.is_a?(Inputs)
          eh = part.list.select { |s| s.name == ".eh_frame" }
          eh.each do |s|
            split_eh_frame(s) if s.records.nil?
            close_eh_frame(s)
          end
          eh[0].align = 8 unless eh.empty?
          @eh_sections.concat(eh)
        end
      end
    end

    # The sections a pattern took, as its SORT says
    def sorted(part, taken)
      sorts = part.names.map(&:sort).uniq
      sorts = taken.map { |_, i| part.names[i].sort }.uniq if sorts.size > 1
      raise Unsupported, "#{part.names.map { |n| n.glob.text }.join(" ")}: sections sorted in different ways in one ( )" if sorts.size > 1
      list = taken.map(&:first)
      return list if (sorts[0].nil? && !part.sort_files) || list.size < 2
      keyed = list.each_with_index.map do |s, i|
        file = part.sort_files ? "#{s.obj.script_archive}\0#{s.obj.script_name}" : ""
        number, name = sort_key(sorts[0], s)
        [file, number, name, i, s]
      end
      keyed.sort! do |a, b|
        c = a[0] <=> b[0]
        c = sorts[0] == :name_alignment ? a[2] <=> b[2] : a[1] <=> b[1] if c == 0
        c = sorts[0] == :name_alignment ? a[1] <=> b[1] : a[2] <=> b[2] if c == 0
        c == 0 ? a[3] <=> b[3] : c
      end
      keyed.map { |k| k[4] }
    end

    # Its number and its name, as far as they count
    def sort_key(sort, s)
      case sort
      when nil then [0, ""]
      when :name then [0, s.name]
      when :alignment then [-s.align, ""]
      when :priority then [priority(s.name), s.name]
      else [-s.align, s.name]
      end
    end

    # .init_array.00101's 101; .ctors.65434 is that of .init_array.00101
    def priority(name)
      n = name[/\.(\d+)\z/, 1]
      return -1 if n.nil?
      name.match?(/\A\.[cd]tors\.\d+\z/) ? 65535 - n.to_i : n.to_i
    end

    def join(to, s)
      type = s.type == SHT_UNWIND ? SHT_PROGBITS : s.type
      if (to.name == ".init_array" || to.name == ".fini_array") && s.name.start_with?(".ctors", ".dtors") && s.size > 0
        raise Unsupported, "#{s.obj.name}: #{s.name} in #{to.name}: its functions are in the other order"
      end
      out = to.out || open_section(to, type, s.flags)
      raise Unsupported, "section #{to.name}: #{s.name} is loaded and others are not" if (out.flags ^ s.flags) & SHF_ALLOC != 0 && !to.type.is_a?(String)
      out.flags |= s.flags & 0x407 if out.flags & SHF_ALLOC != 0
      out.type = type if out.type == SHT_NOBITS && type != SHT_NOBITS && to.type != "NOLOAD"
      out.type = SHT_PROGBITS if out.type != type && type != SHT_NOBITS && out.type != SHT_NOBITS
      s.out = out
      out.inputs << s
      out.align = s.align if s.align > out.align && to.subalign.nil?
      @by_name[to.name] ||= out
    end

    def open_section(to, type, flags)
      flags &= SHF_WRITE | SHF_ALLOC | SHF_EXEC | SHF_TLS
      flags &= ~SHF_ALLOC if !to.type.nil? && to.type != "NOLOAD"
      to.out = OutSection.new(to.name, to.type == "NOLOAD" ? SHT_NOBITS : type, flags, 0)
    end

    # nfld's own sections
    TOLERATED = %w[.note.gnu.build-id .note.gnu.property .eh_frame_hdr .interp].freeze
    ALONE = %w[.dynsym .dynstr .hash .gnu.hash .gnu.version .gnu.version_d .gnu.version_r .rela.dyn .rela.plt .got.plt .dynamic].freeze

    def add_input(s)
      to, part, = taker(s)
      return add_orphan(s).own = true if to.nil?
      if to.discard?
        raise Unsupported, "/DISCARD/ of #{s.name}" unless TOLERATED.include?(s.name)
        return
      end
      # (the tables of the dynamic linker are found by their output section)
      if @dynamic && ALONE.include?(s.name) && (to.name != s.name || part.list.size + (to.out.nil? ? 0 : to.out.inputs.size) > 0)
        raise Unsupported, "#{s.name} in the section #{to.name}: in a dynamic program it has to be one of its own"
      end
      part.list << s
      to.own = true
      join(to, s)
    end

    def irelative_name = ".rela.iplt"

    def drop_discarded
      @build_id = nil if !@build_id.nil? && @build_id.out.nil?
      @hdr_section = nil if !@hdr_section.nil? && @hdr_section.out.nil?
      @interp = nil if !@interp.nil? && @interp.out.nil?
      @property = nil if !@property.nil? && @property.out.nil?
    end

    # A section that no pattern takes gets an output section of its name, after the last one of its kind, as GNU ld places it.
    def add_orphan(s)
      name = { "COMMON" => ".bss", ".tcommon" => ".tbss" }[s.name] || s.name
      to = @sections_by_name[name]&.find { |o| !o.off && (o.out.nil? || (o.out.flags ^ s.flags) & SHF_ALLOC == 0) }
      to ||= new_orphan(s, name)
      if to.parts.last.is_a?(Inputs) && to.parts.last.names.empty?
        part = to.parts.last
      else
        part = Inputs.new(FilePattern.new("*"), [], [], false, false)
        to.parts << part
      end
      part.list << s
      join(to, s)
      to
    end

    def new_orphan(s, name)
      to = OutputStatement.new(name)
      to.orphan = true
      (@sections_by_name[name] ||= []) << to
      kind = orphan_kind(s)
      after = @last_of_kind[kind] || (kind == :none ? nil : place_of_kind(kind))
      if kind == :none
        to.address = [:num, 0]
        @statements << to
      else
        @statements.insert(after.nil? ? place_after(-1) : place_after(@statements.index(after)), to)
        @last_of_kind[kind] = to
      end
      @sections = @statements.select { |x| x.is_a?(OutputStatement) }
      to
    end

    def orphan_kind(s)
      return :none if s.flags & SHF_ALLOC == 0
      return :interp if s.type == SHT_NOTE
      return :tdata if s.flags & SHF_TLS != 0
      return :bss if s.type == SHT_NOBITS
      return :data if s.flags & SHF_WRITE != 0
      return :rel if s.type == SHT_RELA
      s.flags & SHF_EXEC == 0 ? :rodata : :text
    end

    # The section the first orphan of a kind goes after: the one that the kind is called by, else the last that is like it
    def place_of_kind(kind)
      name = { text: ".text", rodata: ".rodata", tdata: ".tdata", data: ".data", bss: ".bss", interp: ".interp", rel: ".rel" }[kind]
      named = @sections.find { |s| s.name == name && !s.off }
      return named unless named.nil?
      loaded = @sections.select { |s| !s.discard? && !s.out.nil? && s.out.flags & SHF_ALLOC != 0 }
      like = ->(mask, want) { loaded.reverse.find { |s| s.out.flags & mask == want } }
      filled = loaded.select { |s| s.out.type != SHT_NOBITS }
      case kind
      when :text then like.(SHF_EXEC, SHF_EXEC)
      when :rodata, :rel, :interp then like.(SHF_WRITE | SHF_EXEC, 0) || like.(SHF_WRITE, 0)
      when :tdata, :data then filled.reverse.find { |s| s.out.flags & SHF_WRITE != 0 } || filled.last
      when :bss then loaded.reverse.find { |s| s.out.type == SHT_NOBITS && s.out.flags & SHF_TLS == 0 } || loaded.last
      end
    end

    # Past the assignments that follow the section, but before one to . that the next section's address comes from. With nothing
    # to follow (-1) it is the first, and starts at the first such address.
    def place_after(at)
      dot = nil
      start = at < 0
      i = at + 1
      while i < @statements.size
        s = @statements[i]
        if s.is_a?(OutputStatement)
          return dot || i
        elsif dot.nil? && s.is_a?(Assign) && s.name == "."
          dot = i unless start
          start = false
        end
        i += 1
      end
      i
    end

    # The parts have to have what the output sections' inputs became.
    def merge_strings
      super
      merged = {}
      @sections.each { |to| to.out&.inputs&.each { |s| merged[s.sources[0]] = s unless s.sources.nil? } }
      return if merged.empty?
      @sections.each do |to|
        to.parts.each do |part|
          next unless part.is_a?(Inputs)
          part.list = part.list.filter_map { |s| s.strings.nil? ? s : merged[s] }
        end
      end
    end

    # ---- expressions

    # A value as a signed 64-bit number (0xffffffff80000000 is a kernel's -2 GiB)
    def wrap(v)
      return v if v >= -0x4000000000000000 && v < 0x4000000000000000
      v &= 0xffffffffffffffff
      v >= 0x8000000000000000 ? v - 0x10000000000000000 : v
    end

    def bits(v) = v & 0xffffffffffffffff

    def aligned(v, to) = to > 1 ? wrap(Nfld.align(v, to)) : v

    # The value; what it is relative to is in @of then: nil for a number. @valid is false when a name in it is not known (yet).
    def value(e)
      case e[0]
      when :num
        @of = nil
        wrap(e[1])
      when :dot then dot_value(@dot)
      when :name then name_value(e[1])
      when :neg then -value(e[1])
      when :inv then ~value(e[1])
      when :not then value(e[1]) == 0 ? 1 : 0
      when :if then value(value(e[1]) != 0 ? e[2] : e[3])
      when :any, :all
        a = value(e[1]) != 0
        b = value(e[2]) != 0
        @of = nil
        (e[0] == :any ? a || b : a && b) ? 1 : 0
      when :call then function(e[1], e[2])
      else binary(e)
      end
    end

    # An address, as it is in the section that the statement is in
    def dot_value(at)
      @of = @here || MOVING
      at - @of.addr
    end

    def absolute(e)
      v = value(e)
      @of.nil? ? v : wrap(v + @of.addr)
    end

    # An operand of two: outside of the sections it is the address itself, inside it is relative to its section
    def operand(e)
      v = value(e)
      if @here.nil? && !@of.nil? && !@of.equal?(FIXED) && !@of.equal?(MOVING)
        v = wrap(v + @of.addr)
        @of = MOVING
      end
      v
    end

    def binary(e)
      a = operand(e[1])
      from = @of
      b = operand(e[2])
      to = @of
      if !from.nil? && !to.nil? && !from.equal?(to)
        a += from.addr
        b += to.addr
        from = to = FIXED
      end
      @of = from.nil? ? to : to.nil? ? from : nil
      case e[0]
      when :add then wrap(a + b)
      when :sub then wrap(a - b)
      when :mul then wrap(a * b)
      when :and then a & b
      when :or then a | b
      when :xor then a ^ b
      when :shl then b >= 0 && b < 64 ? wrap(bits(a) << b) : 0
      when :shr then b >= 0 && b < 64 ? wrap(bits(a) >> b) : 0
      when :div, :mod
        if b == 0
          raise Error, "a division by 0 in a linker script" if @final
          @valid = false
          return 0
        end
        q = a.abs / b.abs
        q = -q if (a < 0) != (b < 0)
        e[0] == :div ? q : a - q * b
      else
        @of = nil
        a = bits(a)
        b = bits(b)
        yes = case e[0]
              when :eq then a == b
              when :ne then a != b
              when :lt then a < b
              when :le then a <= b
              when :gt then a > b
              else a >= b
              end
        yes ? 1 : 0
      end
    end

    def name_value(name)
      known = @known[name]
      if @assigned.key?(name) && !known.nil? && (known.pass == @pass || !@first.key?(name) || @assigning != name)
        @of = known.of
        return known.value
      end
      first = @first[name]
      if first.nil?
        sym = @globals[name]
        if sym.nil? || sym.kind < WEAK || @assigned.key?(name)
          raise Unsupported, "the linker's own name #{name} in an expression" if !sym.nil? && !@assigned.key?(name) && linker_symbol?(sym)
          error("undefined symbol #{name}, used in the linker script") if @final
          @valid = false
          @of = nil
          return 0
        end
        first = [sym.section, sym.value]
      end
      section, v = first
      @of = nil
      return v if section.nil?
      if section.out.nil?
        error("symbol #{name}, used in the linker script, is in a section that was dropped") if @final
        @valid = false
        return 0
      end
      @of = statement_of(section.out)
      wrap(section.addr + v - @of.addr)
    end

    def statement_of(out) = @statement_of[out] ||= @sections.find { |s| out.equal?(s.out) }

    def defined_name?(name)
      known = @known[name]
      return true if @first.key?(name) || (!known.nil? && known.pass == @pass)
      s = @globals[name]
      !@assigned.key?(name) && !s.nil? && s.kind >= SHARED
    end

    def section_named(name)
      return @sections.drop(@number + 1).find { |s| s.kept } if name == "NEXT_SECTION"
      @sections_by_name[name]&.find { |s| !s.off }
    end

    def region_named(name) = @script.regions[name] || raise(Error, "no memory region #{name}")

    def function(name, args)
      case name
      when "ALIGN", "BLOCK"
        if args.size == 2
          v = operand(args[0])
          of = @of
          to = value(args[1])
          @of = of
          return aligned(v, to)
        end
        dot_value(aligned(@dot, value(args[0])))
      when "NEXT"
        v = aligned(@dot, value(args[0]))
        @of = MOVING
        v
      when "ABSOLUTE"
        v = absolute(args[0])
        @of = FIXED
        v
      when "SIZEOF_HEADERS", "sizeof_headers"
        @of = nil
        64 + 56 * @phnum
      when "ADDR", "LOADADDR"
        s = section_named(args[0])
        if s.nil?
          error("no section #{args[0]}, used in the linker script") if @final
          @valid = false
          @of = nil
          return 0
        end
        @of = name == "ADDR" ? s : FIXED
        name == "ADDR" ? 0 : s.load_addr
      when "SIZEOF", "ALIGNOF"
        s = section_named(args[0])
        @of = nil
        s.nil? ? 0 : name == "SIZEOF" ? s.size : s.alignment
      when "ORIGIN", "LENGTH"
        region = region_named(args[0])
        @of = nil
        name == "ORIGIN" ? region.start : region.size
      when "DEFINED"
        @of = nil
        defined_name?(args[0]) ? 1 : 0
      when "CONSTANT"
        @of = nil
        case args[0]
        when "MAXPAGESIZE" then @page
        when "COMMONPAGESIZE" then PAGE
        else raise Error, "CONSTANT(#{args[0]})"
        end
      when "SEGMENT_START"
        v = args[0] == "text-segment" ? @o.image_base : @o.starts[".#{args[0]}"]
        @of = nil
        v.nil? ? value(args[1]) : v
      when "MAX", "MIN"
        a = operand(args[0])
        from = @of
        b = operand(args[1])
        if !from.nil? && !@of.nil? && !from.equal?(@of)
          a += from.addr
          b += @of.addr
          from = @of = MOVING
        end
        @of ||= from
        (name == "MAX") == (bits(a) > bits(b)) ? a : b
      when "LOG2CEIL"
        v = bits(value(args[0]))
        @of = nil
        v < 2 ? 0 : (v - 1).bit_length
      when "DATA_SEGMENT_ALIGN"
        page = value(args[0])
        @of = MOVING
        @relro_from = aligned(@dot, page) + (@dot & page - 1)
      when "DATA_SEGMENT_RELRO_END"
        more = value(args[0])
        v = absolute(args[1])
        @of = MOVING
        return v if !@o.relro || @relro_from.nil?
        more = 0 if @gotplt_section.nil? # (what is read-only of .got.plt; without one .data starts there)
        @relro_to = aligned(v + more, PAGE)
        @relro_to - more
      when "DATA_SEGMENT_END" then value(args[0])
      when "ASSERT"
        v = value(args[0])
        error(args[1]) if @final && v == 0
        v
      else raise Error, "internal: #{name}"
      end
    end

    # ---- addresses

    # Walks the statements until nothing changes. final: the errors are told, and the names and sections get what was found.
    def settle(final)
      @statement_of = {}
      @tls_most = @sections.map { |s| !s.out.nil? && s.out.flags & SHF_TLS != 0 ? s.out.align : 1 }.max || 1
      @final = false
      @phnum = 0
      state = nil
      40.times do
        now = walk
        break if now == state
        state = now
      end
      if final
        @final = true
        raise Error, "the linker script's addresses do not settle" if walk != state
        check
      end
      place_names
    end

    def walk
      @pass += 1
      @dot = @inserted ? @default_start : 0
      @default_at = @dot
      @relro_from = nil
      @relro_to = nil
      @here = nil
      @number = -1
      @script.regions.each_value do |r|
        r.start = absolute(r.origin)
        r.size = absolute(r.length)
        r.current = r.start
        r.last = nil
      end
      @default_last = nil
      @statements.each do |s|
        case s
        when Assign
          assign_name(s)
          @default_at = @dot if s.name == "."
        when Check then assertion(s)
        else
          @number += 1
          place_section(s) unless s.discard? || s.off
        end
      end
      @loads = nil
      find_segments
      @sections.map { |s| [s.addr, s.size, s.load_addr, s.kept] } + @known.map { |_, k| [k.value, k.of.nil?] } + [@phnum]
    end

    def assertion(c)
      return unless @final
      @valid = true
      v = value(c.value)
      error(c.text) if @valid && v == 0
    end

    def assign_name(a)
      return unless a.wanted
      @valid = true
      if a.name == "."
        v = value(a.value)
        to = wrap(v + (@of.nil? ? (@here.nil? ? 0 : @here.addr) : @of.addr))
        return unless @valid
        unless @here.nil?
          if to < @dot
            error("section #{@here.name}: . cannot go back from 0x#{bits(@dot).to_s(16)} to 0x#{bits(to).to_s(16)}") if @final
            return
          end
          @here.forced = true unless v == 0 && leaves_empty?(a.value)
          fill_gap(@dot, to)
        end
        @dot = to
        return
      end
      @here.named = true unless @here.nil?
      @assigning = a.name
      v = value(a.value)
      @assigning = nil
      return unless @valid
      @known[a.name] = Known.new(v, @of || @here, @pass)
    end

    # Which assignments to . do not make an empty section one of the output (GNU ld's list): 0, . + 0, a name that is 0, and
    # ALIGN(. != 0 ? ... : ...)
    def leaves_empty?(e)
      case e[0]
      when :num, :name then true
      when :add then e[1][0] == :dot && (e[2][0] == :num || e[2][0] == :name || e[2][0] == :if)
      when :call then e[1] == "ALIGN" && e[2].size == 1 && e[2][0][0] == :if
      else false
      end
    end

    def place_section(s)
      out = s.out
      s.forced = false
      s.named = false
      region = s.region
      if region.nil? && s.address.nil? && !@script.regions.empty?
        region = region_for(s)
        if region.nil? && @final && s.kept && loaded?(s)
          error("no memory region for section #{s.name}")
        end
      end
      @valid = true
      least = s.align.nil? ? 1 : value(s.align)
      s.alignment = [out.nil? ? 1 : out.align, least].max
      s.alignment = [s.alignment, value(s.subalign)].max unless s.subalign.nil? || out.nil?
      s.alignment = [s.alignment, @tls_most].max if !out.nil? && out.flags & SHF_TLS != 0 # (the segment starts at a multiple of it)
      fixed = @o.starts[s.name]
      if !fixed.nil? then at = fixed
      elsif s.address.nil?
        at = aligned(region.nil? ? @default_at : region.current, s.alignment)
      else
        at = aligned(absolute(s.address), least)
      end
      saved = @dot
      s.addr = at
      @dot = at
      @here = s
      @fill = s.fill
      @gaps = @final ? [] : nil
      subalign = s.subalign.nil? ? nil : value(s.subalign)
      s.parts.each { |p| place_part(p, subalign) }
      @here = nil
      s.size = @dot - at
      s.kept = s.size > 0 || s.forced || s.own
      thread = !out.nil? && out.type == SHT_NOBITS && out.flags & SHF_TLS != 0
      place_load_address(s, region, at)
      if (!s.kept && !s.named) || s.orphan && !loaded?(s)
        finish_section(s) if @final
        @dot = saved
        return
      end
      @dot = at if thread # (.tbss takes no room: each thread's copy has it)
      if region.nil? then @default_at = @dot
      else
        region.current = @dot
        too_large(s, region, @dot) if @final
      end
      s.lma_region.current = s.load_addr + (thread || !filled?(s) ? 0 : s.size) if !s.lma_region.nil? && !s.lma_region.equal?(region)
      too_large(s, s.lma_region, s.lma_region.current) if @final && !s.lma_region.nil? && !s.lma_region.equal?(region)
      finish_section(s) if @final
    end

    def too_large(s, region, at)
      over = at - region.start - region.size
      error("section #{s.name} does not fit in region #{region.name}: it is #{over} bytes too small") if over > 0
    end

    def loaded?(s) = s.out.nil? ? s.type.nil? || s.type == "NOLOAD" : s.out.flags & SHF_ALLOC != 0

    # Whether the file has bytes for it
    def filled?(s) = s.out.nil? ? s.parts.any? { |p| p.is_a?(Bytes) } : s.out.type != SHT_NOBITS || (s.type.nil? && s.parts.any? { |p| p.is_a?(Bytes) })

    # The first region whose attributes the section has: r is read-only, w is data that is not, x is code
    def region_for(s)
      flags = flags_of(s)
      return nil if flags & SHF_ALLOC == 0
      has = "al"
      has += flags & SHF_WRITE == 0 ? "r" : "w"
      has += "x" if flags & SHF_EXEC != 0
      @script.regions.each_value do |r|
        yes = false
        no = false
        turned = false
        r.flags.downcase.each_char do |c|
          if c == "!" then turned = !turned
          elsif has.include?(c == "i" ? "l" : c) then turned ? no = true : yes = true
          end
        end
        return r if yes && !no
      end
      nil
    end

    # Where the section is loaded: AT, AT>, else as far from its address as the one before it in the region
    def place_load_address(s, region, at)
      last = region.nil? ? @default_last : region.last
      if !s.lma.nil? then s.load_addr = absolute(s.lma)
      elsif !s.lma_region.nil? && !s.lma_region.equal?(region)
        s.load_addr = aligned(s.lma_region.current, s.align_input ? s.alignment : s.align.nil? ? 1 : value(s.align))
      elsif !s.lma_region.nil? || last.nil? then s.load_addr = at
      elsif at < last.addr + last.size && at + s.size > last.addr then s.load_addr = last.load_addr + last.size
      else s.load_addr = at + last.load_addr - last.addr
      end
      return if thread_zero?(s)
      return unless loaded?(s) && s.lma_region.nil? && (s.size > 0 || (last.nil? && s.load_addr != at))
      region.nil? ? @default_last = s : region.last = s
    end

    def place_part(p, subalign)
      case p
      when Assign then assign_name(p)
      when Check then assertion(p)
      when Fill then @fill = p.value
      when Bytes
        p.section.addr = @dot
        unless p.value.nil? || !@final
          size = p.section.size
          v = absolute(p.value)
          p.section.data = [bits(v)].pack("Q<").byteslice(0, size)
        end
        @gaps << p.section unless @gaps.nil?
        @dot += p.section.size
      else
        p.list.each do |s|
          at = aligned(@dot, subalign || s.align)
          fill_gap(@dot, at) if at > @dot
          s.addr = at
          s.sources&.each { |from| from.addr = at }
          @gaps << s unless @gaps.nil?
          @dot = at + s.size
        end
      end
    end

    # The bytes of =0x90 or FILL in what lies between the sections
    # and, without one, the no-operations of GNU ld in x86-64's code
    NOPS = ["", "\x90", "\x66\x90", "\x0f\x1f\0", "\x0f\x1f\x40\0", "\x0f\x1f\x44\0\0", "\x66\x0f\x1f\x44\0\0", "\x0f\x1f\x80\0\0\0\0",
            "\x0f\x1f\x84\0\0\0\0\0", "\x66\x0f\x1f\x84\0\0\0\0\0", "\x66\x2e\x0f\x1f\x84\0\0\0\0\0"].map(&:b).freeze

    def fill_gap(from, to)
      return if @gaps.nil? || to <= from || @here.nil?
      return if @fill.nil? && (@machine == AARCH64 || @here.out.nil? || @here.out.flags & SHF_EXEC == 0)
      return if !@here.out.nil? && @here.out.type == SHT_NOBITS && @here.parts.none? { |p| p.is_a?(Bytes) }
      gap = Section.new(nil, "*fill*", SHT_PROGBITS, 0, to - from, 1, 0)
      size = to - from
      gap.data = @fill.nil? ? NOPS[10] * (size / 10) + NOPS[size % 10] : (@fill * (size / @fill.bytesize + 1)).byteslice(0, size)
      gap.addr = from
      @gaps << gap
    end

    # The output section has its inputs in the order of their places, and those of the script itself.
    def finish_section(s)
      return unless s.kept
      if s.out.nil?
        data = s.type != "NOLOAD" && s.parts.any? { |p| p.is_a?(Bytes) }
        open_section(s, data ? SHT_PROGBITS : SHT_NOBITS, flags_of(s))
      elsif s.type != "NOLOAD" && s.out.type == SHT_NOBITS && s.parts.any? { |p| p.is_a?(Bytes) }
        s.out.type = SHT_PROGBITS
      end
      out = s.out
      out.inputs = @gaps
      @gaps.each { |x| x.out = out }
      out.size = s.size
      out.addr = s.addr
      out.align = s.alignment
      @by_name[s.name] ||= out
    end

    # ---- segments

    class Segment
      attr_reader :type, :sections
      attr_accessor :flags, :pos, :addr, :load_addr, :filesz, :memsz, :align, :headers

      def initialize(type, flags, sections)
        @type = type
        @flags = flags
        @sections = sections
        @pos = 0
        @addr = 0
        @load_addr = 0
        @filesz = 0
        @memsz = 0
        @align = 1
        @headers = false
      end
    end

    # Which sections are loaded together: the segments of PHDRS, else GNU ld's choice
    def find_segments
      loaded = @sections.select { |s| s.kept && loaded?(s) && !s.discard? && !s.off }
      if !@script.phdrs.nil?
        @phnum = @script.phdrs.size
        choose_phdrs(loaded)
        return
      end
      list = loaded.select { |s| s.size > 0 && !thread_zero?(s) }
      list = list.each_with_index.sort_by { |s, i| [s.load_addr, i] }.map(&:first)
      @loads = []
      last = nil
      list.each do |s|
        if last.nil? || !together?(last, s)
          @loads << Segment.new(1, 4, [])
        end
        @loads.last.sections << s
        @loads.last.flags |= segment_flags(s)
        last = s
      end
      others = 1 # (PT_GNU_STACK)
      others += 1 if loaded.any? { |s| s.name == ".interp" }
      others += 1 if loaded.any? { |s| s.name == ".interp" }
      others += 1 if @dynamic
      others += loaded.count { |s| !s.out.nil? && s.out.type == SHT_NOTE }
      others += 1 if loaded.any? { |s| !s.out.nil? && s.out.flags & SHF_TLS != 0 }
      others += 1 unless @hdr_section.nil?
      others += 1 if !@relro_to.nil?
      others += 1 unless @property.nil?
      count = @loads.size + others
      @phnum = count if count > @phnum
    end

    def thread_zero?(s) = !s.out.nil? && s.out.type == SHT_NOBITS && s.out.flags & SHF_TLS != 0

    # (one of the script's own bytes only is not writable, as GNU ld has it, and one of . only is)
    def flags_of(s)
      return s.out.flags unless s.out.nil?
      s.parts.any? { |p| p.is_a?(Bytes) } ? SHF_ALLOC : SHF_ALLOC | SHF_WRITE
    end

    def segment_flags(s)
      flags = flags_of(s)
      4 | (flags & SHF_WRITE == 0 ? 0 : 2) | (flags & SHF_EXEC == 0 ? 0 : 1)
    end

    def together?(last, s)
      stop = last.load_addr + last.size
      return false if last.load_addr - last.addr != s.load_addr - s.addr || s.load_addr < stop
      return false if Nfld.align(stop, @page) < s.load_addr & ~@page_mask
      return false if !filled?(last) && filled?(s)
      return true if stop - 1 & ~@page_mask == s.load_addr & ~@page_mask # (one page has one protection)
      flags = segment_flags(s) ^ @loads.last.flags
      flags & 1 == 0 && (flags & 2 == 0 || segment_flags(s) & 2 == 0)
    end

    def choose_phdrs(loaded)
      current = nil
      @script.phdrs.each { |p| p.sections = [] }
      loaded.each do |s|
        names = s.phdrs
        if names.nil?
          current ||= @script.phdrs.select { |p| p.type == 1 }.first(1).map(&:name)
          names = current
        else
          current = names
        end
        next if names == ["NONE"]
        names.each do |name|
          p = @script.phdrs.find { |x| x.name == name } || raise(Error, "section #{s.name}: no #{name} in PHDRS")
          p.sections << s unless p.type == 1 && thread_zero?(s)
        end
      end
    end

    def layout
      settle(true)
      kept = @sections.select { |s| s.kept && !s.discard? && !s.off }
      kept.each { |s| finish_section(s) if s.out.nil? }
      @outs = kept.map(&:out)
      @outs.each_with_index { |out, i| out.index = i + 1 }
      overlaps(kept) if @o.check_sections
      if @script.phdrs.nil?
        segments = @loads
      else
        segments = @script.phdrs.map do |p|
          flags = p.flags || p.sections.map { |s| segment_flags(s) }.inject(0) { |all, f| all | f } | (p.file_header || p.headers ? 4 : 0)
          Segment.new(p.type, flags, p.sections)
        end
      end
      place_segments(segments, kept)
      @segments = segments
      tls = @outs.select { |out| out.flags & SHF_TLS != 0 }
      @tls = tls.empty? ? nil : tls
      unless tls.empty?
        @tls_align = tls.map(&:align).max
        @tls_start = tls[0].addr
        raise Error, "the thread's variables start at 0x#{@tls_start.to_s(16)}, not a multiple of their alignment" if @tls_start % @tls_align != 0
        @tls_size = tls.last.addr + tls.last.size - @tls_start
        @tls_end = Nfld.align(@tls_start + @tls_size, @tls_align)
      end
      @outs.each do |out| # (what is not loaded has its places from 0 on)
        next if out.flags & SHF_ALLOC != 0
        out.inputs.each do |s|
          s.addr -= out.addr
          s.sources&.each { |from| from.addr = s.addr }
        end
        out.addr = 0
      end
      @end = kept.select { |s| loaded?(s) }.map { |s| s.addr + s.size }.max || 0
      @relro = nil
      return if @relro_to.nil?
      first = kept.find { |s| loaded?(s) && s.addr >= @relro_from }
      @relro = [first.addr, @relro_to, first.out.pos] if !first.nil? && first.addr < @relro_to
    end

    def overlaps(kept)
      last = nil
      kept.select { |s| loaded?(s) && s.size > 0 && !thread_zero?(s) }.sort_by(&:addr).each do |s|
        error("section #{s.name} at 0x#{bits(s.addr).to_s(16)} overlaps #{last.name}") if !last.nil? && s.addr < last.addr + last.size
        last = s
      end
      check
    end

    # The places in the file. A segment's are as far apart as its addresses, and as far into a page.
    def place_segments(segments, kept)
      head = 64 + 56 * @phnum
      pos = head
      loads = segments.select { |g| g.type == 1 && !g.sections.empty? }
      placed = {}
      loads.each_with_index do |g, i|
        first = g.sections[0]
        apart = first.addr - first.load_addr
        g.sections.each_cons(2) do |a, b|
          if b.addr < a.addr + a.size || b.addr - b.load_addr != apart
            raise Unsupported, "sections #{a.name} and #{b.name} are in one segment and not in its order"
          end
        end
        phdr = @script.phdrs&.at(segments.index { |x| x.equal?(g) })
        at = pos + (first.addr - pos) % @page
        with = phdr.nil? ? !@o.magic && i == 0 && first.addr % @page >= head : phdr.file_header || phdr.headers
        if with && (phdr.nil? || i == 0)
          from = phdr.nil? || phdr.file_header ? 0 : 64
          @headers_loaded = first.addr - at if from == 0
        elsif with then raise Unsupported, "FILEHDR or PHDRS in a segment that is not the first"
        else from = at
        end
        g.pos = from
        g.addr = first.addr - (at - from)
        g.load_addr = first.load_addr - (at - from)
        last = g.sections.last
        g.memsz = last.addr + last.size - g.addr
        full = g.sections.reverse.find { |s| filled?(s) && s.size > 0 }
        g.filesz = full.nil? ? at - from : full.addr + full.size - g.addr
        g.sections.each do |s|
          s.out.pos = g.pos + s.addr - g.addr unless placed.key?(s)
          placed[s] = true
        end
        pos = [pos, g.pos + g.filesz].max
      end
      if !@script.phdrs.nil?
        @script.phdrs.each_with_index { |p, i| place_other(segments[i], p, head) if p.type != 1 || p.sections.empty? }
        @script.phdrs.each_with_index { |p, i| segments[i].load_addr = absolute(p.at) unless p.at.nil? }
      end
      kept.each do |s|
        next if placed.key?(s)
        if loaded?(s) && (s.size == 0 || !filled?(s)) # (where its address would be)
          g = loads.find { |x| s.addr >= x.addr && s.addr <= x.addr + x.memsz }
          s.out.pos = g.nil? ? pos : [g.pos + s.addr - g.addr, g.pos + g.filesz].min
          next
        end
        pos = loaded?(s) ? pos + (s.addr - pos) % @page : Nfld.align(pos, s.out.align)
        s.out.pos = pos
        pos += s.size
      end
      @file_end = pos
    end

    # A segment of PHDRS that is no PT_LOAD: where its sections are
    def place_other(g, p, head)
      g.align = 8
      if p.file_header || p.headers
        g.pos = p.file_header ? 0 : 64
        g.filesz = g.memsz = p.headers ? head - g.pos : 64
        g.addr = g.load_addr = @headers_loaded.nil? ? 0 : @headers_loaded + g.pos
      end
      return if g.sections.empty?
      first = g.sections[0]
      last = g.sections.last
      g.align = g.sections.map(&:alignment).max
      g.pos = first.out.pos
      g.addr = first.addr
      g.load_addr = first.load_addr
      g.memsz = last.addr + last.size - first.addr
      full = g.sections.reverse.find { |s| filled?(s) }
      g.filesz = full.nil? ? 0 : full.addr + full.size - first.addr
    end

    def program_headers
      heads = "".b
      ph = lambda do |type, flags, pos, addr, load, filesz, memsz, align|
        heads << [type, flags, pos, addr, load, filesz, memsz, align].pack("VVQ<Q<Q<Q<Q<Q<")
      end
      each = ->(g) { ph.(g.type, g.flags, g.pos, g.addr, g.load_addr, g.filesz, g.memsz, g.type == 1 ? @page : g.align) }
      unless @script.phdrs.nil?
        @segments.each { |g| each.(g) }
        check_rwx(heads)
        return heads
      end
      one = ->(type, flags, o, align) { ph.(type, flags, o.pos, o.addr, o.addr, o.size, o.size, align) }
      interp = @outs.find { |o| o.name == ".interp" }
      unless interp.nil?
        raise Error, "the program headers are not loaded: the script leaves no room for them (SIZEOF_HEADERS)" if @headers_loaded.nil?
        ph.(6, 4, 64, @headers_loaded + 64, @headers_loaded + 64, 56 * @phnum, 56 * @phnum, 8)
        one.(3, 4, interp, 1)
      end
      @segments.each { |g| each.(g) }
      one.(2, 6, @dynamic_section.out, 8) if @dynamic
      @outs.each { |o| one.(4, 4, o, o.align) if o.type == SHT_NOTE && o.flags & SHF_ALLOC != 0 }
      unless @tls.nil?
        full = @tls.reverse.find { |o| o.type != SHT_NOBITS }
        ph.(7, 4, @tls[0].pos, @tls_start, @tls_start, full.nil? ? 0 : full.addr + full.size - @tls_start, @tls_size, @tls_align)
      end
      unless @hdr_section.nil?
        ph.(0x6474e550, 4, file_pos(@hdr_section), @hdr_section.addr, @hdr_section.addr, @hdr_section.size, @hdr_section.size, 4)
      end
      ph.(0x6474e551, @o.exec_stack ? 7 : 6, 0, 0, 0, 0, @o.stack_size, 16)
      unless @relro.nil?
        size = @relro[1] - @relro[0]
        ph.(0x6474e552, 4, @relro[2], @relro[0], @relro[0], size, size, 1)
      end
      ph.(0x6474e553, 4, file_pos(@property), @property.addr, @property.addr, @property.size, @property.size, 8) unless @property.nil?
      ph.(0, 0, 0, 0, 0, 0, 0, 0) while heads.bytesize < 56 * @phnum
      raise Error, "internal: #{heads.bytesize / 56} program headers, not #{@phnum}" if heads.bytesize != 56 * @phnum
      check_rwx(heads)
      heads
    end

    # ---- names

    # Gives the script's names their values: an address in a section moves with it (and a shared library shows it so)
    def place_names
      each_assign do |a|
        next if a.name == "." || !a.wanted
        s = @globals[a.name]
        known = @known[a.name]
        if known.nil? # (found once the linker's sections are there)
          s.linker = !@final
          next
        end
        moved = !s.section.nil? || s.linker
        s.linker = false
        of = known.of
        v = known.value
        if of.equal?(FIXED) then of = nil
        elsif !of.nil?
          at = wrap(v + of.addr)
          of = anchor_of(of, at)
          v = of.nil? ? at : at - of.addr
        end
        s.section = of.nil? ? nil : anchor(of)
        s.value = v
        copy_type(s, a.value)
        if @final && @pic && moved != !s.section.nil?
          raise Unsupported, "#{a.name}: whether it is an address was not known before the linker's sections were made"
        end
      end
    end

    # NAME = FUNCTION: it is a function too
    def copy_type(s, e)
      return unless e[0] == :name
      from = @globals[e[1]]
      s.type = from.type if !from.nil? && from.type != STT_IFUNC && from.type != STT_TLS
    end

    # A section of the output for an address of one that is not there, or of none: the last that starts before it
    def anchor_of(of, at)
      return of if of.kept && !of.out.nil?
      list = @sections.select { |s| s.kept && !s.out.nil? && loaded?(s) && !thread_zero?(s) }
      list.reverse.find { |s| s.addr <= at } || list[0]
    end

    def anchor(of)
      a = of.anchor
      if a.nil?
        a = Section.new(nil, of.name, SHT_NOBITS, of.out.flags, 0, 1, 0)
        of.anchor = a
      end
      a.out = of.out
      a.addr = of.addr
      a
    end

    def define_linker_symbols
      set = lambda do |name, addr|
        s = @globals[name]
        next if s.nil? || s.kind >= WEAK
        s.kind = STRONG
        s.linker = true
        s.value = addr
      end
      set.("__ehdr_start", @headers_loaded) unless @headers_loaded.nil?
      @got_base = (@machine == AARCH64 ? @got_section || @gotplt_section : @gotplt_section || @got_section)&.addr || @end
      set.("_GLOBAL_OFFSET_TABLE_", @got_base)
      set.("__GNU_EH_FRAME_HDR", @hdr_section.nil? ? 0 : @hdr_section.addr)
      set.("_DYNAMIC", @dynamic_section.addr) if @dynamic
      @thread_pointer = thread_pointer
      set.("_TLS_MODULE_BASE_", tls_module_base)
      @globals.each_value do |s|
        next if s.kind >= WEAK
        name = boundary(s.name)
        out = name.nil? ? nil : @outs.find { |o| o.name == name }
        unless out.nil?
          set.(s.name, s.name.start_with?("__start_") ? out.addr : out.addr + out.size)
          s.other = @o.start_stop_visibility unless @o.start_stop_visibility == 0
        end
        error("undefined symbol #{s.name} (-u)") if s.kind < SHARED && !@shared && @o.undefined.include?(s.name)
      end
    end

    # A program without its entry's name starts where its code does.
    def entry_address
      start = @globals[@o.entry]
      return address(start) if !start.nil? && start.kind >= WEAK
      return 0 if @shared
      code = @outs.find { |o| o.name == ".text" }
      at = code.nil? ? 0 : code.addr
      $stderr.puts "nfld: warning: no entry symbol #{@o.entry}: the program starts at 0x#{bits(at).to_s(16)}"
      at
    end

    # What a script with INSERT adds to: the places GNU ld gives (its names are nfld's own, but for PROVIDE)
    DEFAULT = <<~TEXT.freeze
      SECTIONS
      {
        PROVIDE(__executable_start = .);
        . = . + SIZEOF_HEADERS;
        .interp : { *(.interp) }
        .note.gnu.build-id : { *(.note.gnu.build-id) }
        .hash : { *(.hash) }
        .gnu.hash : { *(.gnu.hash) }
        .dynsym : { *(.dynsym) }
        .dynstr : { *(.dynstr) }
        .gnu.version : { *(.gnu.version) }
        .gnu.version_d : { *(.gnu.version_d) }
        .gnu.version_r : { *(.gnu.version_r) }
        .rela.dyn : { *(.rela.dyn) }
        .rela.plt : { *(.rela.plt) PROVIDE_HIDDEN(__rela_iplt_start = .); *(.rela.iplt) PROVIDE_HIDDEN(__rela_iplt_end = .); }
        . = ALIGN(CONSTANT(MAXPAGESIZE));
        .init : { KEEP(*(SORT_NONE(.init))) }
        .plt : { *(.plt) }
        .text : { *(.text .text.* .gnu.linkonce.t.*) }
        .fini : { KEEP(*(SORT_NONE(.fini))) }
        PROVIDE(__etext = .);
        PROVIDE(_etext = .);
        PROVIDE(etext = .);
        . = ALIGN(CONSTANT(MAXPAGESIZE));
        .rodata : { *(.rodata .rodata.* .gnu.linkonce.r.*) }
        .eh_frame_hdr : { *(.eh_frame_hdr) }
        .eh_frame : { KEEP(*(.eh_frame)) }
        .gcc_except_table : ONLY_IF_RO { *(.gcc_except_table .gcc_except_table.*) }
        . = DATA_SEGMENT_ALIGN(CONSTANT(MAXPAGESIZE), CONSTANT(COMMONPAGESIZE));
        .gcc_except_table : ONLY_IF_RW { *(.gcc_except_table .gcc_except_table.*) }
        .tdata : { *(.tdata .tdata.* .gnu.linkonce.td.*) }
        .tbss : { *(.tbss .tbss.* .gnu.linkonce.tb.*) *(.tcommon) }
        .preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array)) PROVIDE_HIDDEN(__preinit_array_end = .); }
        .init_array :
        {
          PROVIDE_HIDDEN(__init_array_start = .);
          KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
          KEEP(*(.init_array))
          PROVIDE_HIDDEN(__init_array_end = .);
        }
        .fini_array :
        {
          PROVIDE_HIDDEN(__fini_array_start = .);
          KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
          KEEP(*(.fini_array))
          PROVIDE_HIDDEN(__fini_array_end = .);
        }
        .ctors : { KEEP(*crtbegin*.o(.ctors)) KEEP(*(EXCLUDE_FILE(*crtend*.o) .ctors)) KEEP(*(SORT(.ctors.*))) KEEP(*(.ctors)) }
        .dtors : { KEEP(*crtbegin*.o(.dtors)) KEEP(*(EXCLUDE_FILE(*crtend*.o) .dtors)) KEEP(*(SORT(.dtors.*))) KEEP(*(.dtors)) }
        .data.rel.ro : { *(.data.rel.ro .data.rel.ro.* .gnu.linkonce.d.rel.ro.*) }
        .dynamic : { *(.dynamic) }
        .got : { *(.got) }
        . = DATA_SEGMENT_RELRO_END(SIZEOF(.got.plt) >= 24 ? 24 : 0, .);
        .got.plt : { *(.got.plt) }
        .data : { *(.data .data.* .gnu.linkonce.d.*) }
        PROVIDE(_edata = .);
        PROVIDE(edata = .);
        PROVIDE(__bss_start = .);
        .bss : { *(.bss .bss.* .gnu.linkonce.b.*) *(COMMON) . = ALIGN(. != 0 ? 8 : 1); }
        . = ALIGN(8);
        PROVIDE(_end = .);
        PROVIDE(end = .);
        . = DATA_SEGMENT_END(.);
      }
    TEXT
  end

  class ScriptLinker < Linker
    include Scripted
  end

  class Aarch64ScriptLinker < Aarch64Linker
    include Scripted

    # Islands are where the pattern puts the code: after each 64 MB of it, and after the last of the output section. (An output
    # section's inputs are made again with each layout.)
    def island(s)
      found = @island_of[s]
      return found unless found.nil?
      parts = statement_of(s.out).parts.select { |p| p.is_a?(Inputs) && !p.list.empty? }
      last = parts.reverse.find { |p| p.list.any? { |x| x.flags & SHF_EXEC != 0 } }
      waiting = []
      room = 0
      parts.each do |part|
        list = []
        part.list.each do |input|
          list << input
          waiting << input
          room += input.size
          next if room < ISLAND_EVERY
          list << put_island(s.out, waiting)
          waiting = []
          room = 0
        end
        if part.equal?(last) && !waiting.empty?
          list << put_island(s.out, waiting)
          waiting = []
          room = 0
        end
        part.list = list
      end
      waiting.each { |input| @island_of[input] = @islands.last } # (what follows the last code is data)
      @island_of[s]
    end
  end
end
