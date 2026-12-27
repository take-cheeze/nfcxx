# nfld for macOS on arm64: a linker for Mach-O programs, dynamic libraries and bundles (docs/notes/nfld.md, "macOS"). scripts/nfld.rb
# loads this file and comes here for the command line that clang gives Apple's ld (-arch arm64).
#
# The steps, each a method of MachLinker#link: read the inputs, cut into pieces at their symbols; find each undefined name in the
# libraries, in their order; drop the pieces that another file has too, or that nothing uses (-dead_strip); see what the
# relocations need (GOT slots, stubs); give addresses; copy the pieces and apply the relocations; make the tables of
# __LINKEDIT and the ad-hoc signature, without which no arm64 program runs.

module Nfld
  MACH_PAGE = 0x4000

  class MachOptions
    attr_accessor :out, :kind, :inputs, :paths, :framework_paths, :sysroot, :entry, :install_name, :current, :compatibility, :rpaths,
                  :dead_strip, :strip, :undefined, :forced, :exported, :unexported, :min_os, :sdk, :sections, :headerpad, :max_names, :map,
                  :stack_size, :uuid, :sign, :keep_private, :section_aligns, :order_file, :dependencies, :trace, :objc, :all_load, :export_dynamic, :loader, :aliases, :dead_dylibs, :app_extension,
                  :warn, :platform, :init, :umbrella, :clients, :sub_libraries, :reexported, :flat, :interposable, :no_weak_exports, :why_load,
                  :dylibs_first, :encrypted, :data_const, :fatal, :renames, :segment_renames, :segprots, :local_strip, :local_keep, :standard_paths, :function_starts, :mark_dead_strippable

    def initialize
      @out = "a.out"
      @kind = 2             # MH_EXECUTE; 6: MH_DYLIB, 8: MH_BUNDLE
      @inputs = []          # [:file, path, how], [:lib, name, how], [:framework, name, how]; how: nil, :weak, :reexport, :needed, :force
      @paths = []
      @framework_paths = []
      @sysroot = ""
      @entry = "_main"
      @install_name = nil
      @current = 0
      @compatibility = 0
      @rpaths = []
      @dead_strip = false
      @strip = 0            # 1: no debug map (-S), 2: no local symbols either (-x)
      @undefined = :error   # or :dynamic, :warn
      @forced = []          # -u
      @exported = nil       # Names
      @unexported = nil
      @min_os = 0
      @sdk = 0
      @sections = []        # -sectcreate: [segment, section, file]
      @order_file = nil
      @dependencies = nil   # -dependency_info: the file to write
      @section_aligns = {}  # -sectalign: "segment,section" => bytes
      @headerpad = 32
      @max_names = false
      @map = nil
      @stack_size = 0
      @uuid = true
      @sign = nil           # (nil: where code that is not signed does not run)
      @platform = nil       # 1 macOS, 2 iOS, ...
      @init = nil
      @umbrella = nil
      @clients = []         # -allowable_client
      @sub_libraries = []   # -sub_library, -sub_umbrella: the libraries' names that are passed on
      @reexported = nil     # Names
      @flat = false         # -flat_namespace
      @interposable = false
      @no_weak_exports = false
      @why_load = false
      @dylibs_first = false
      @encrypted = nil      # (nil: a program for a device)
      @data_const = true
      @fatal = false
      @renames = {}         # -rename_section: "segment,section" => [segment, section]
      @segment_renames = {}
      @segprots = {}        # -segprot: a segment => [the most, at the start]
      @local_strip = nil    # Names: -non_global_symbols_strip_list
      @local_keep = nil
      @trace = false
      @objc = false
      @all_load = false
      @export_dynamic = false
      @loader = nil
      @aliases = []
      @dead_dylibs = false
      @app_extension = false
      @warn = true
      @standard_paths = true
      @function_starts = true
      @mark_dead_strippable = false
    end
  end

  # Whether a command line is one for Apple's ld
  def self.mach_line?(argv) = argv.include?("-arch") || argv.include?("-platform_version") || argv.include?("-syslibroot")

  # 1.2.3 as Mach-O has it: 16 bits, 8 and 8
  def self.mach_version(option, text)
    raise Error, "#{option}: #{text} is no version" unless text.match?(/\A\d+(\.\d+){0,4}\z/)
    a, b, c = text.split(".").map(&:to_i)
    (a & 0xffff) << 16 | ((b || 0) & 255) << 8 | (c || 0) & 255
  end

  # -platform_version's names: the number, the name in text stubs, the first version whose dyld reads chained fixups, and whether
  # programs are made for a store that encrypts them, and signed by another tool than the linker
  PLATFORMS = {
    "macos" => [1, "macos", 0, false], "ios" => [2, "ios", 0xd0400, true], "tvos" => [3, "tvos", 0xe0000, true],
    "watchos" => [4, "watchos", 0x70000, true], "mac-catalyst" => [6, "maccatalyst", 0xe0000, false],
    "ios-simulator" => [7, "ios-simulator", 0xe0000, false], "tvos-simulator" => [8, "tvos-simulator", 0xe0000, false],
    "watchos-simulator" => [9, "watchos-simulator", 0x70000, false], "xros" => [11, "xros", 0, true],
    "xros-simulator" => [12, "xros-simulator", 0, false]
  }.freeze
  PLATFORM_ROWS = PLATFORMS.each_value.to_h { |row| [row[0], row] }.freeze
  PLATFORM_OPTIONS = {
    "-macos_version_min" => 1, "-macosx_version_min" => 1, "-ios_version_min" => 2, "-iphoneos_version_min" => 2, "-tvos_version_min" => 3,
    "-watchos_version_min" => 4, "-maccatalyst_version_min" => 6, "-ios_simulator_version_min" => 7, "-iphonesimulator_version_min" => 7,
    "-tvos_simulator_version_min" => 8, "-watchos_simulator_version_min" => 9
  }.freeze

  def self.mach_platform(o, option, number)
    raise Unsupported, "#{option}: for two platforms" unless o.platform.nil? || o.platform == number
    o.platform = number
  end

  # rwx and the like
  def self.protection(text) = (text.include?("r") ? 1 : 0) | (text.include?("w") ? 2 : 0) | (text.include?("x") ? 4 : 0)

  MACH_IGNORED = %w[-demangle  -no_demangle -dynamic -execute -search_paths_first -pie -no_deduplicate
                    -noall_load -fixup_chains -warn_commons -keep_dwarf_unwind -no_keep_dwarf_unwind -no_warn_duplicate_libraries
                    -warn_duplicate_libraries -ld_new -reproducible -no_objc_category_merging -objc_relative_method_lists
                    -no_objc_relative_method_lists -data_in_code_info -no_data_in_code_info -no_implicit_dylibs
                    -twolevel_namespace -no_dead_strip_inits_and_terms -bind_at_load
                    -no_eh_labels -no_branch_islands -no_order_inits -no_order_data -prebind -noprebind -single_module
                    -print_statistics -v -no_pie -data_const -no_arch_warnings -arch_multiple
                    -nofixprebinding -merge_zero_fill_sections -order_file_statistics -debug_variant -allow_heap_execute -warn_unused_dylibs
                    -no_warn_unused_dylibs -warn_weak_exports -no_warn_inits -warn_compact_unwind -force_cpusubtype_ALL -multi_module
                    -no_warn_reduced_section_align -dead_strip_inits_and_terms -not_for_dyld_shared_cache -no_implicit_dylibs].to_h { |n| [n, true] }.freeze
  MACH_IGNORED_VALUES = %w[-lto_library -mllvm -object_path_lto -multiply_defined -oso_prefix -add_ast_path -objc_abi_version
                           -final_output -debug_variant_name -client_name -mcpu
                           -commons -source_version -image_base -seg1addr -dirty_data_list -unaligned_pointers -weak_reference_mismatches
                           -deployment_target_mismatches -max_default_common_align].to_h { |n| [n, true] }.freeze

  def self.parse_mach(argv)
    o = MachOptions.new
    argv = argv.flat_map { |a| a.start_with?("@") && File.file?(a[1..]) ? response_file(File.read(a[1..])) : [a] }
    i = 0
    value = lambda do |a|
      i += 1
      raise Error, "#{a} needs a value" if i >= argv.size
      argv[i]
    end
    while i < argv.size
      a = argv[i]
      if MACH_IGNORED.key?(a) || MACH_IGNORED_VALUES.key?(a) # (before the options that start with a letter, such as -lto_library)
        value.(a) if MACH_IGNORED_VALUES.key?(a)
        i += 1
        next
      end
      case a
      when "-o" then o.out = value.(a)
      when "-arch"
        arch = value.(a)
        raise Unsupported, "-arch #{arch}: only arm64" if arch != "arm64"
      when "-platform_version"
        platform = value.(a)
        row = PLATFORM_ROWS[platform.to_i] || PLATFORMS[platform.tr(" ", "-")]
        raise Unsupported, "-platform_version #{platform}: not supported" if row.nil?
        mach_platform(o, a, row[0])
        o.min_os = mach_version(a, value.(a))
        o.sdk = mach_version(a, value.(a))
      when /\A-\w+_version_min\z/
        raise Unsupported, "option #{a}: not supported for macOS" unless PLATFORM_OPTIONS.key?(a)
        mach_platform(o, a, PLATFORM_OPTIONS[a])
        o.min_os = mach_version(a, value.(a))
      when "-adhoc_codesign" then o.sign = true
      when "-no_encryption" then o.encrypted = false
      when "-encryptable" then o.encrypted = true
      when "-init" then o.forced << (o.init = value.(a))
      when "-umbrella" then o.umbrella = value.(a)
      when "-allowable_client" then o.clients << value.(a)
      when "-sub_library", "-sub_umbrella" then o.sub_libraries << value.(a)
      when "-reexported_symbols_list" then o.reexported = names_list(value.(a), o.reexported)
      when "-flat_namespace" then o.flat = true
      when "-interposable" then o.interposable = true
      when "-no_weak_exports" then o.no_weak_exports = true
      when "-why_load", "-whyload" then o.why_load = true
      when "-search_dylibs_first" then o.dylibs_first = true
      when "-no_data_const" then o.data_const = false
      when "-fatal_warnings" then o.fatal = true
      when "-rename_section"
        from = "#{value.(a)},#{value.(a)}"
        o.renames[from] = [value.(a), value.(a)]
      when "-rename_segment"
        from = value.(a)
        o.segment_renames[from] = value.(a)
      when "-segprot"
        segment = value.(a)
        o.segprots[segment] = [protection(value.(a)), protection(value.(a))]
      when "-pagezero_size"
        raise Unsupported, "-pagezero_size: less than 4 GB" if value.(a).hex < 0x100000000 # (more is 4 GB)
      when "-non_global_symbols_strip_list" then o.local_strip = names_list(value.(a), o.local_strip)
      when "-non_global_symbols_no_strip_list" then o.local_keep = names_list(value.(a), o.local_keep)
      when "-alias_list"
        path = value.(a)
        raise Error, "cannot open #{path}" unless File.file?(path)
        File.read(path).split("\n").each do |line|
          words = line.sub(/#.*/, "").split
          next if words.empty?
          raise Error, "#{path}: not a name and its alias: #{line}" if words.size != 2
          o.aliases << words
        end
      when "-sdk_version" then o.sdk = mach_version(a, value.(a))
      when "-syslibroot" then o.sysroot = value.(a)
      when "-dylib" then o.kind = 6
      when "-bundle" then o.kind = 8
      when "-r" then o.kind = 1
      when "-keep_private_externs" then o.keep_private = true
      when "-L" then o.paths << value.(a)
      when "-F" then o.framework_paths << value.(a)
      when "-Z" then o.standard_paths = false
      when /\A-L(.+)/ then o.paths << $1
      when /\A-F(.+)/ then o.framework_paths << $1
      when "-l" then o.inputs << [:lib, value.(a), nil]
      when /\A-(weak|reexport|needed|hidden|upward)-l(.+)/ then o.inputs << [:lib, $2, { "weak" => :weak, "reexport" => :reexport, "needed" => :needed, "hidden" => :hidden, "upward" => :upward }[$1]]
      when "-framework" then o.inputs << [:framework, value.(a).split(",")[0], nil]
      when /\A-(weak|reexport|needed|upward)_framework\z/ then o.inputs << [:framework, value.(a).split(",")[0], { "weak" => :weak, "reexport" => :reexport, "needed" => :needed, "upward" => :upward }[$1]]
      when /\A-(weak|reexport|needed|upward)_library\z/ then o.inputs << [:file, value.(a), { "weak" => :weak, "reexport" => :reexport, "needed" => :needed, "upward" => :upward }[$1]]
      when "-force_load" then o.inputs << [:file, value.(a), :force]
      when "-load_hidden" then o.inputs << [:file, value.(a), :hidden]
      when "-all_load" then o.all_load = true
      when "-ObjC" then o.objc = true
      when "-filelist"
        list, dir = value.(a).split(",", 2)
        raise Error, "cannot open #{list}" unless File.file?(list)
        File.read(list).split("\n").each { |f| o.inputs << [:file, dir.nil? || f.start_with?("/") ? f : File.join(dir, f), nil] unless f.empty? }
      when "-e" then o.entry = value.(a)
      when "-u" then o.forced << value.(a)
      when "-install_name", "-dylib_install_name" then o.install_name = value.(a)
      when "-current_version", "-dylib_current_version" then o.current = mach_version(a, value.(a))
      when "-compatibility_version", "-dylib_compatibility_version" then o.compatibility = mach_version(a, value.(a))
      when "-rpath" then o.rpaths << value.(a)
      when "-dead_strip" then o.dead_strip = true
      when "-dead_strip_dylibs" then o.dead_dylibs = true
      when "-S" then o.strip = 1 if o.strip == 0
      when "-x", "-s" then o.strip = 2
      when "-undefined"
        how = value.(a)
        o.undefined = { "error" => :error, "dynamic_lookup" => :dynamic, "warning" => :warn, "suppress" => :dynamic }[how]
        raise Error, "-undefined #{how}: error, warning, suppress or dynamic_lookup" if o.undefined.nil?
      when "-U" then (o.aliases << [:lookup, value.(a)])
      when "-alias" then o.aliases << [value.(a), value.(a)]
      when "-exported_symbol" then (o.exported ||= Names.new).add(value.(a), nil)
      when "-unexported_symbol" then (o.unexported ||= Names.new).add(value.(a), nil)
      when "-exported_symbols_list" then o.exported = names_list(value.(a), o.exported)
      when "-unexported_symbols_list" then o.unexported = names_list(value.(a), o.unexported)
      when "-no_exported_symbols" then o.exported ||= Names.new
      when "-export_dynamic" then o.export_dynamic = true
      when "-sectalign"
        section = "#{value.(a)},#{value.(a)}"
        bytes = value.(a).to_i(16)
        raise Error, "-sectalign #{section}: not a power of two up to 0x4000" if bytes < 1 || bytes > MACH_PAGE || bytes & (bytes - 1) != 0
        o.section_aligns[section] = bytes
      when "-order_file" then o.order_file = value.(a)
      when "-dependency_info" then o.dependencies = value.(a)
      when "-sectcreate" then o.sections << [value.(a), value.(a), value.(a)]
      when "-headerpad" then o.headerpad = value.(a).hex
      when "-headerpad_max_install_names" then o.max_names = true
      when "-map" then o.map = value.(a)
      when "-stack_size" then o.stack_size = value.(a).hex
      when "-bundle_loader" then o.loader = value.(a)
      when "-no_uuid" then o.uuid = false
      when "-random_uuid" then o.uuid = true
      when "-no_adhoc_codesign" then o.sign = false
      when "-application_extension" then o.app_extension = true
      when "-no_application_extension" then o.app_extension = false
      when "-mark_dead_strippable_dylib" then o.mark_dead_strippable = true
      when "-no_function_starts" then o.function_starts = false
      when "-function_starts" then o.function_starts = true
      when "-w" then o.warn = false
      when "-t" then o.trace = true
      when /\A-l(.+)/ then o.inputs << [:lib, $1, nil]
      when /\A-O\d?\z/ then nil
      when /\A-/ then raise Unsupported, "option #{a}: not supported for macOS"
      else o.inputs << [:file, a, nil]
      end
      i += 1
    end
    o.platform ||= 1
    row = PLATFORM_ROWS[o.platform]
    o.sign = !row[3] if o.sign.nil?
    o.encrypted = row[3] if o.encrypted.nil?
    raise Unsupported, "a system before #{row[1]} #{row[2] >> 16}.#{row[2] >> 8 & 255}: its dyld reads no chained fixups" if o.min_os < row[2] && o.kind != 1
    o
  end

  # A file with a name (or a pattern) a line, and # before what is none
  def self.names_list(path, names)
    raise Error, "cannot open #{path}" unless File.file?(path)
    names ||= Names.new
    File.read(path).split("\n").each do |line|
      line = line.sub(/#.*/, "").strip
      names.add(line, nil) unless line.empty?
    end
    names
  end

  # A name. kind: 0 undefined, 1 a dynamic library's, 2 common, 3 defined weakly, 4 defined.
  class MachSymbol
    attr_accessor :name, :kind, :piece, :value, :size, :align, :obj, :dylib, :hidden, :weak_ref, :got, :stub, :objc_stub, :kept, :user, :tlv,
                  :weak_import, :wanted, :import, :index, :reexported, :original, :flat, :alt

    def initialize(name)
      @name = name
      @kind = 0
      @piece = nil        # (defined and nil: an absolute value)
      @value = 0          # in the piece
      @size = 0           # of a common
      @align = 0
      @obj = nil
      @dylib = nil
      @hidden = true      # (every definition so far is private to the output)
      @weak_ref = true    # every reference is a weak one
      @got = -1
      @stub = -1
      @objc_stub = -1
      @kept = false       # (-dead_strip: a root)
      @user = nil         # the first file that needs it
      @tlv = false
      @weak_import = false # (a library's weak definition: another image's may replace it)
      @wanted = false     # (it is in the list of names to look for)
      @import = nil       # its numbers in the chained fixups' imports, by addend
      @index = 0          # in the symbol table
      @reexported = false # (a library's, which the output passes on)
      @original = nil     # (its name there, when that is another one)
      @flat = false       # -undefined dynamic_lookup: any image's
      @alt = false        # (.alt_entry: a name inside a piece)
    end
  end

  # What is kept or dropped as a whole: a section's bytes from a symbol to the next one, a string, a constant
  class MachPiece
    attr_accessor :obj, :section, :from, :size, :align, :out, :addr, :live, :twin, :rels, :symbol, :unwind, :data, :marked, :fde, :names

    def initialize(obj, section, from, size, align)
      @obj = obj
      @section = section  # the input's (MachInput), nil for the linker's own
      @from = from        # in the section
      @size = size
      @align = align
      @out = nil
      @addr = 0
      @live = true
      @twin = nil         # the piece that is used in place of this one
      @rels = nil         # five words each: the place in the piece, type | length << 4, symbol, addend, symbol to subtract or nil
      @symbol = nil       # (one without a name, for relocations that are against the section)
      @unwind = nil       # [place, length, encoding, personality, LSDA, its addend], for each function
      @fde = nil          # .eh_frame's records of its functions that the compact form does not describe (MachFde)
      @data = nil
      @marked = false
      @names = 0          # how many external names are defined here still
    end
  end

  # An input section
  class MachInput
    attr_accessor :segment, :name, :addr, :size, :pos, :align, :relpos, :relcount, :flags, :pieces, :starts

    def type = @flags & 255

    def zero? = type == 1 || type == 0x12 || type == 0xc

    # The piece that has a place: starts and pieces are in order
    def piece_at(at)
      low = 0
      high = @starts.size - 1
      while low < high
        mid = (low + high + 1) / 2
        @starts[mid] <= at ? low = mid : high = mid - 1
      end
      @pieces[low]
    end
  end

  # A record of __eh_frame that is kept: its bytes with the places in it that change
  class MachFde
    attr_accessor :obj, :pos, :size, :cie, :function, :offset, :lsda, :lsda_add, :lsda_at, :addr, :width

    def initialize(obj, pos, size, cie)
      @obj = obj
      @pos = pos
      @size = size
      @cie = cie
      @addr = 0
    end
  end

  class MachCie
    attr_accessor :obj, :pos, :size, :personality, :personality_at, :lsda_width, :width, :has_lsda, :addr, :used

    def initialize(obj, pos, size)
      @obj = obj
      @pos = pos
      @size = size
      @personality = nil
      @personality_at = 0
      @lsda_width = 0
      @width = 8
      @has_lsda = false
      @addr = 0
      @used = false
    end
  end

  # The part of a universal file for arm64: [place, size]
  def self.mach_slice(name, data)
    magic = data.byteslice(0, 4)
    return [0, data.bytesize] unless magic == "\xca\xfe\xba\xbe".b || magic == "\xca\xfe\xba\xbf".b
    wide = magic.getbyte(3) == 0xbf
    count = data.byteslice(4, 4).unpack1("N")
    count.times do |i|
      row = data.byteslice(8 + i * (wide ? 32 : 20), wide ? 32 : 20).unpack(wide ? "NNQ>Q>" : "NNNN")
      return [row[2], row[3]] if row[0] == 0x0100000c && row[1] & 0xffffff < 2
    end
    raise Error, "#{name}: a universal file without arm64"
  end

  # The value and the place after it of an unsigned LEB128
  def self.uleb(data, at)
    v = 0
    shift = 0
    loop do
      b = data.getbyte(at)
      at += 1
      v |= (b & 127) << shift
      shift += 7
      return [v, at] if b < 128
    end
  end

  def self.put_uleb(out, v)
    loop do
      if v < 128
        out << [v].pack("C")
        return
      end
      out << [v & 127 | 128].pack("C")
      v >>= 7
    end
  end

  class MachObject
    attr_reader :name, :data, :base, :sections, :symbols, :subsections, :options, :imageinfo, :eh_frame, :debug, :time
    attr_accessor :archive_member, :platforms

    MACHINE = 0x0100000c

    def initialize(name, data, base, size, time)
      @name = name
      @data = data
      @base = base
      @size = size
      @time = time          # (of its file, for the debug map)
      @sections = []
      @symbols = []         # by number: a MachSymbol, or nil
      @options = []         # LC_LINKER_OPTION: what it asks to be linked with
      @imageinfo = nil      # Objective-C's flags
      @eh_frame = nil
      @unwind = nil
      @debug = {}           # __DWARF's sections by name
      @names = nil
      raise Unsupported, "#{name}: LLVM bitcode (clang -flto)" if data.byteslice(base, 4) == "\xde\xc0\x17\x0b".b || data.byteslice(base, 4) == "BC\xc0\xde".b
      raise Error, "#{name}: not a Mach-O file" if size < 32 || data.byteslice(base, 4) != "\xcf\xfa\xed\xfe".b
      raise Unsupported, "#{name}: not a file for arm64" if word(4) != MACHINE || word(8) & 0xffffff == 2
      raise Error, "#{name}: not an object file (type #{word(12)})" if word(12) != 1
    end

    def word(at) = @data.byteslice(@base + at, 4).unpack1("V")

    def cstring(at)
      stop = @data.index("\0", at)
      @data.byteslice(at, stop - at)
    end

    def symbol_name(i) = cstring(@strtab + word(@symoff + 16 * i))

    # The load commands; yields nothing, gives the external symbols' rows to the linker by each_external
    def read
      at = 32
      flags = word(24)
      @subsections = flags & 0x2000 != 0
      @nsyms = 0
      @platforms = [] # (two in an object for macOS and Mac Catalyst)
      word(16).times do
        cmd = word(at)
        size = word(at + 4)
        raise Error, "#{@name}: its load commands are damaged" if size < 8 || at + size > @size
        case cmd
        when 0x19 then read_segment(at)
        when 2
          @symoff = word(at + 8)
          @nsyms = word(at + 12)
          @strtab = @base + word(at + 16)
        when 0x32
          @platforms << word(at + 8)
        when 0x2d
          @options << @data.byteslice(@base + at + 12, size - 12).split("\0").first(word(at + 8))
        end
        at += size
      end
      @rows = @data.byteslice(@base + (@symoff || 0), 16 * @nsyms).unpack("VVQ<" * @nsyms) if @nsyms > 0
      @rows ||= []
      cut
    end

    def read_segment(at)
      count = word(at + 64)
      count.times do |i|
        h = @base + at + 72 + 80 * i
        s = MachInput.new
        s.name = @data.byteslice(h, 16).unpack1("Z*")
        s.segment = @data.byteslice(h + 16, 16).unpack1("Z*")
        s.addr, s.size, pos, align, relpos, s.relcount, s.flags = @data.byteslice(h + 32, 36).unpack("Q<Q<VVVVV")
        s.pos = @base + pos
        s.relpos = @base + relpos
        s.align = 1 << align
        raise Error, "#{@name}: section #{s.name} is outside the file" if !s.zero? && s.size > 0 && pos + s.size > @size
        @sections << s
      end
    end

    # What the output has of a section: nil for debug information and what the linker makes anew
    def kept?(s) = s.flags & 0x02000000 == 0 && s.segment != "__DWARF" && s.segment != "__LD" && s.segment != "__LLVM"

    # Cuts the sections into pieces: at the symbols when the file says that this may be done, and strings and constants each
    def cut
      cuts = Array.new(@sections.size)
      i = 0
      n = @rows.size
      while i < n
        info = @rows[i + 1]
        if info & 0xee == 0x0e && (info >> 16 & 0x200 == 0) # (defined in a section, no debugging entry, not .alt_entry)
          number = (info >> 8 & 255) - 1
          raise Error, "#{@name}: a symbol of section #{number + 1}" if @sections[number].nil?
          (cuts[number] ||= []) << @rows[i + 2] - @sections[number].addr if @data.getbyte(@strtab + @rows[i]) != 76 # (L...: a label)
        end
        i += 3
      end
      @sections.each_with_index do |s, number|
        s.pieces = []
        s.starts = []
        if s.name == "__compact_unwind" && s.segment == "__LD" then @unwind = s
        elsif s.name == "__eh_frame" then @eh_frame = s
        elsif s.name == "__objc_imageinfo" then @imageinfo = @data.byteslice(s.pos + 4, 4).unpack1("V") if s.size >= 8
        elsif s.segment == "__DWARF" then @debug[s.name] = s
        elsif kept?(s)
          starts = case s.type
                   when 2 then string_starts(s)
                   when 3 then every(s, 4)
                   when 4 then every(s, 8)
                   when 14 then every(s, 16)
                   when 5 then every(s, 8)
                   else @subsections ? ([0] + (cuts[number] || [])).uniq.sort : [0]
                   end
          starts.pop while starts.size > 1 && starts.last >= s.size && s.size > 0
          s.starts = starts
          s.pieces = starts.each_with_index.map do |from, k|
            align = from == 0 ? s.align : [s.align, from & -from].min
            MachPiece.new(self, s, from, (starts[k + 1] || s.size) - from, align)
          end
        end
      end
    end

    def every(s, unit) = (0...[s.size / unit, 1].max).map { |k| unit * k }

    def string_starts(s)
      text = @data.byteslice(s.pos, s.size)
      starts = [0]
      at = 0
      while (stop = text.index("\0", at))
        at = stop + 1
        break if at >= s.size
        starts << at
      end
      starts
    end

    # Yields each symbol that is no debugging entry: its number, name, type, section number, description and value
    def each_symbol
      i = 0
      n = @nsyms
      while i < n
        info = @rows[3 * i + 1]
        yield i, info & 255, info >> 8 & 255, info >> 16, @rows[3 * i + 2] if info & 0xe0 == 0
        i += 1
      end
    end

    # Yields each debugging entry (a stab, which an output of -r has): its text, type, section number, description and value
    def each_stab
      i = 0
      while i < @nsyms
        info = @rows[3 * i + 1]
        yield cstring(@strtab + @rows[3 * i]), info & 255, info >> 8 & 255, info >> 16, @rows[3 * i + 2] if info & 0xe0 != 0
        i += 1
      end
    end

    def piece_symbol(piece)
      s = piece.symbol
      return s unless s.nil?
      s = MachSymbol.new(nil)
      s.kind = 4
      s.piece = piece
      s.obj = self
      piece.symbol = s
    end

    # The piece's symbol and the place in it of an address of the file; nil when no section that is kept has it
    def at_address(address)
      s = @sections.find { |x| address >= x.addr && address < x.addr + x.size } || @sections.find { |x| address == x.addr + x.size && x.size > 0 }
      return nil if s.nil? || s.pieces.empty?
      piece = s.piece_at(address - s.addr)
      [piece_symbol(piece), address - s.addr - piece.from]
    end

    # An input section's relocations in the order of their places, five words each as MachPiece#rels has them, but with places in the section
    def relocations(s)
      rows = @data.byteslice(s.relpos, 8 * s.relcount).unpack("V*")
      all = []
      i = 0
      n = rows.size
      addend = nil
      from = nil
      while i < n
        off = rows[i]
        info = rows[i + 1]
        i += 2
        raise Unsupported, "#{@name}: a scattered relocation" if off & 0x80000000 != 0
        type = info >> 28
        length = info >> 25 & 3
        number = info & 0xffffff
        external = info >> 27 & 1 == 1
        if type == 10 # ADDEND: of the next one
          addend = number >= 0x800000 ? number - 0x1000000 : number
          next
        end
        if type == 1 # SUBTRACTOR: from the next one
          raise Unsupported, "#{@name}: a difference of sections" unless external
          from = @symbols[number]
          next
        end
        raise Unsupported, "#{@name}(#{s.name}): relocation type #{type} (arm64e's?)" if type > 9
        add = addend || 0
        if type == 0 || type == 7
          text = @data.byteslice(s.pos + off, length == 3 ? 8 : 4)
          raise Error, "#{@name}: a relocation outside section #{s.name}" if text.nil? || text.bytesize < 4 || length < 2
          add = text.unpack1(length == 3 ? "q<" : "l<") if type == 0
        end
        if external
          sym = @symbols[number]
          raise Error, "#{@name}: a relocation against no symbol" if sym.nil?
        else
          target = @sections[number - 1]
          raise Error, "#{@name}: a relocation against section #{number}" if target.nil?
          at = type == 0 ? add : target.addr + add
          raise Unsupported, "#{@name}: a relocation against section #{target.name}" if target.pieces.empty?
          piece = target.piece_at(at - target.addr)
          sym = piece_symbol(piece)
          add = at - target.addr - piece.from
        end
        all << [off, type | length << 4, sym, add, from]
        addend = nil
        from = nil
      end
      all.each_with_index.sort_by { |row, k| row[0] * 0x100000 + k }.map(&:first)
    end

    # Gives the pieces their relocations, and the functions' their unwind information
    def relate
      @sections.each do |s|
        next if s.pieces.empty? || s.relcount == 0
        k = 0
        last = s.pieces.size - 1
        relocations(s).each do |off, type, sym, add, from|
          k += 1 while k < last && s.starts[k + 1] <= off
          piece = s.pieces[k]
          (piece.rels ||= []) << off - piece.from << type << sym << add << from
        end
      end
      read_unwind unless @unwind.nil?
      read_eh_frame unless @eh_frame.nil?
    end

    def read_unwind
      at = {}
      relocations(@unwind).each { |off, _, sym, add, _| at[off] = [sym, add] }
      (@unwind.size / 32).times do |i|
        sym, add = at[32 * i]
        next if sym.nil?
        length, encoding = @data.byteslice(@unwind.pos + 32 * i + 8, 8).unpack("VV")
        personality = at[32 * i + 16]
        lsda = at[32 * i + 24]
        next if sym.piece.nil?
        (sym.piece.unwind ||= []) << [sym.value + add, length, encoding, personality.nil? ? nil : personality[0], lsda.nil? ? nil : lsda[0], lsda.nil? ? 0 : lsda[1]]
      end
    end

    # __eh_frame: its records about functions that have no compact description, or one that says to look here
    def read_eh_frame
      s = @eh_frame
      at = {}
      relocations(s).each { |off, type, sym, add, from| at[off] = [type, sym, add, from] }
      cies = {}
      pos = 0
      while pos + 4 <= s.size
        size = @data.byteslice(s.pos + pos, 4).unpack1("V")
        break if size == 0
        raise Unsupported, "#{@name}: 64-bit __eh_frame record" if size == 0xffffffff
        raise Error, "#{@name}: __eh_frame is cut off" if pos + 4 + size > s.size
        id = @data.byteslice(s.pos + pos + 4, 4).unpack1("V")
        if id == 0 then cies[pos] = read_cie(s, pos, size + 4, at)
        else
          cie = cies[pos + 4 - id]
          raise Error, "#{@name}: an FDE in __eh_frame has no CIE" if cie.nil?
          read_fde(s, pos, size + 4, cie, at)
        end
        pos += size + 4
      end
    end

    # A pointer of __eh_frame, relative to its place: [symbol, addend]
    def eh_pointer(s, off, width, at)
      v = @data.byteslice(s.pos + off, width).unpack1(width == 8 ? "q<" : "l<")
      type, sym, add, from = at[off]
      return at_address(s.addr + off + v) if sym.nil?
      return [sym, 0] if type & 15 == 7 # (a GOT slot)
      return [sym, add] if from.nil?
      start = from.piece.nil? ? s.addr + from.value : from.piece.section.addr + from.piece.from + from.value # (the place that is subtracted)
      [sym, add + s.addr + off - start]
    end

    def pointer_width(encoding)
      raise Unsupported, "#{@name}: a pointer of __eh_frame with encoding 0x#{encoding.to_s(16)}" if encoding & 0x70 != 0x10
      case encoding & 15
      when 0, 4, 12 then 8
      when 3, 11 then 4
      else raise Unsupported, "#{@name}: a pointer of __eh_frame with encoding 0x#{encoding.to_s(16)}"
      end
    end

    def read_cie(s, pos, size, at)
      cie = MachCie.new(self, s.pos + pos, size)
      p = s.pos + pos + 9
      text = cstring(p)
      p += text.bytesize + 1
      return cie unless text.start_with?("z")
      _, p = Nfld.uleb(@data, p)
      _, p = Nfld.uleb(@data, p) # (a small negative number: as many bytes)
      _, p = Nfld.uleb(@data, p)
      _, p = Nfld.uleb(@data, p)
      text.byteslice(1, text.bytesize).each_char do |c|
        case c
        when "P"
          width = pointer_width(@data.getbyte(p) & 0x7f)
          raise Unsupported, "#{@name}: a personality of __eh_frame that is no GOT slot" if width != 4 || @data.getbyte(p) & 0x80 == 0
          cie.personality_at = p + 1 - s.pos - pos
          cie.personality = eh_pointer(s, p + 1 - s.pos, 4, at)&.first
          p += 5
        when "L"
          cie.lsda_width = pointer_width(@data.getbyte(p))
          p += 1
        when "R"
          cie.width = pointer_width(@data.getbyte(p))
          p += 1
        end
      end
      cie
    end

    def read_fde(s, pos, size, cie, at)
      sym, add = eh_pointer(s, pos + 8, cie.width, at)
      return if sym.nil? || sym.piece.nil?
      place = sym.value + add
      known = sym.piece.unwind&.find { |u| u[0] == place }
      return if !known.nil? && known[2] >> 24 & 15 != 3
      fde = MachFde.new(self, s.pos + pos, size, cie)
      fde.function = sym
      fde.offset = add
      fde.width = @data.byteslice(s.pos + pos + 8 + cie.width, cie.width).unpack1(cie.width == 8 ? "q<" : "l<") # (the function's size)
      if cie.lsda_width > 0
        _, p = Nfld.uleb(@data, s.pos + pos + 8 + 2 * cie.width)
        fde.lsda_at = p - s.pos - pos
        if @data.byteslice(p, cie.lsda_width) != "\0".b * cie.lsda_width || at.key?(p - s.pos)
          fde.lsda, fde.lsda_add = eh_pointer(s, p - s.pos, cie.lsda_width, at)
        end
      end
      (sym.piece.fde ||= []) << fde
      sym.piece.unwind = (sym.piece.unwind || []).reject { |u| u[0] == place } << [place, fde.width, 0x03000000, nil, nil, fde]
    end
  end

  # A dynamic library or its text stub (.tbd): its name and the names it has: name -> 1 (a weak definition) | 2 (thread-local)
  class MachDylib
    attr_reader :path, :name, :tables, :current, :compatibility, :reexports
    attr_accessor :how, :ordinal, :used, :strong, :explicit

    def initialize(path, platform)
      @path = path
      @platform = platform
      @name = path
      @tables = []        # its own names and those of the libraries it re-exports, in one Hash each
      @current = 0x10000
      @compatibility = 0x10000
      @reexports = []     # paths
      @how = nil
      @ordinal = 0
      @used = false
      @strong = false     # (a reference to it is not a weak one)
      @explicit = true
    end

    def flags(name)
      @tables.each do |t|
        f = t[name]
        return f unless f.nil?
      end
      nil
    end

    def read_binary(data, base, size)
      word = ->(at) { data.byteslice(base + at, 4).unpack1("V") }
      raise Error, "#{@path}: not a Mach-O file" if data.byteslice(base, 4) != "\xcf\xfa\xed\xfe".b
      raise Unsupported, "#{@path}: not a file for arm64" if word.(4) != MachObject::MACHINE
      raise Error, "#{@path}: neither a dynamic library nor a program (type #{word.(12)})" unless [6, 9, 2].include?(word.(12))
      at = 32
      platforms = []
      trie = nil
      symtab = nil
      word.(16).times do
        cmd = word.(at)
        length = word.(at + 4)
        case cmd
        when 0xd
          @name = data.byteslice(base + at + word.(at + 8), length).unpack1("Z*")
          @current = word.(at + 16)
          @compatibility = word.(at + 20)
        when 0x32 then platforms << word.(at + 8)
        when 0x8000001f then @reexports << data.byteslice(base + at + word.(at + 8), length).unpack1("Z*")
        when 0x22, 0x80000022 then trie = [word.(at + 40), word.(at + 44)]
        when 0x80000033 then trie = [word.(at + 8), word.(at + 12)]
        when 2 then symtab = [word.(at + 8), word.(at + 12), word.(at + 16)]
        end
        at += length
      end
      raise Error, "#{@path}: made for #{PLATFORM_ROWS[platforms[0]]&.at(1) || "platform #{platforms[0]}"}" unless platforms.empty? || platforms.include?(@platform)
      names = {}
      if !trie.nil? && trie[1] > 0 then read_trie(data.byteslice(base + trie[0], trie[1]), 0, "".b, names)
      elsif !symtab.nil?
        symtab[1].times do |i|
          name, type, _, desc = data.byteslice(base + symtab[0] + 16 * i, 8).unpack("VCCv")
          next if type & 0xf1 != 1 || type & 0x0e == 0
          at = base + symtab[2] + name
          names[data.byteslice(at, data.index("\0", at) - at)] = desc & 0x80 != 0 ? 1 : 0
        end
      end
      @tables = [names]
    end

    def read_trie(trie, at, prefix, names)
      size, at = Nfld.uleb(trie, at)
      if size > 0
        flags, = Nfld.uleb(trie, at)
        names[prefix] = (flags >> 2 & 1) | (flags & 3 == 1 ? 2 : 0)
      end
      at += size
      count = trie.getbyte(at)
      at += 1
      count.times do
        stop = trie.index("\0", at)
        edge = trie.byteslice(at, stop - at)
        child, at = Nfld.uleb(trie, stop + 1)
        read_trie(trie, child, prefix + edge, names)
      end
    end

    # The stub's documents: each a library, the first this one, the others those it re-exports that have no file
    def read_stub(text)
      raise Unsupported, "#{@path}: a text stub of another version than 4" unless text.start_with?("--- !tapi-tbd\n") && text.match?(/^tbd-version:\s*4$/)
      target = PLATFORM_ROWS[@platform][1]
      docs = {}
      doc = nil
      section = ""
      ours = true
      pos = 0
      while pos < text.bytesize
        stop = text.index("\n", pos) || text.bytesize
        line = text.byteslice(pos, stop - pos)
        start = pos
        pos = stop + 1
        if line.start_with?("---")
          doc = { "names" => {}, "reexports" => [], "current" => 0x10000, "compatibility" => 0x10000 }
          next
        end
        at = line.index(":")
        next if at.nil? || doc.nil?
        value = line.byteslice(at + 1, line.bytesize).strip
        if value.start_with?("[") && !value.include?("]") # (a list of several lines)
          stop = text.index("]", pos) || text.bytesize
          pos = (text.index("\n", stop) || text.bytesize) + 1
          value = text.byteslice(start + at + 1, stop - start - at) if ours || !line.start_with?(" ") || line.include?("targets:")
        end
        key = line.byteslice(0, at)
        if !key.start_with?(" ")
          section = key
          case key
          when "install-name"
            doc["name"] = value.delete("'\"")
            docs[doc["name"]] = doc
          when "current-version" then doc["current"] = Nfld.mach_version(key, value.delete("'\""))
          when "compatibility-version" then doc["compatibility"] = Nfld.mach_version(key, value.delete("'\""))
          end
          next
        end
        key = key.delete(" -")
        if key == "targets"
          targets = list(value)
          ours = targets.include?("arm64-#{target}") || targets.include?("arm64e-#{target}")
          next
        end
        next unless ours
        if section == "reexportedlibraries" || section == "reexported-libraries" then doc["reexports"].concat(list(value)) if key == "libraries"
        elsif section == "exports" || section == "reexports" then take(doc["names"], key, value)
        end
      end
      first = docs.values.first
      raise Error, "#{@path}: a text stub without a library" if first.nil?
      @name = first["name"]
      @current = first["current"]
      @compatibility = first["compatibility"]
      gather(docs, first, {})
    end

    # (a re-exported library's own ones too)
    def gather(docs, doc, seen)
      return if seen.key?(doc["name"])
      seen[doc["name"]] = true
      @tables << doc["names"]
      doc["reexports"].each { |name| docs.key?(name) ? gather(docs, docs[name], seen) : @reexports << name }
    end

    def list(value) = value.delete("[]'\"\n ").split(",").reject(&:empty?)

    def take(names, key, value) # (the keys without their hyphens)
      case key
      when "symbols" then list(value).each { |n| names[n] = 0 }
      when "weaksymbols" then list(value).each { |n| names[n] = 1 }
      when "threadlocalsymbols" then list(value).each { |n| names[n] = 2 }
      when "objcclasses"
        list(value).each do |n|
          names["_OBJC_CLASS_$_#{n}"] = 0
          names["_OBJC_METACLASS_$_#{n}"] = 0
        end
      when "objcehtypes" then list(value).each { |n| names["_OBJC_EHTYPE_$_#{n}"] = 0 }
      when "objcivars" then list(value).each { |n| names["_OBJC_IVAR_$_#{n}"] = 0 }
      end
    end
  end

  # A static library with the index of BSD's ar (__.SYMDEF)
  class MachArchive
    attr_reader :name
    attr_accessor :hidden

    def initialize(name, data, base, size, time)
      @name = name
      @data = data
      @base = base
      @stop = base + size
      @time = time
      @read = {}
      @index = nil
      @hidden = false
    end

    # A member's name, the place and the size of its bytes, and the place of the next one
    def header(at)
      size = @data.byteslice(at + 48, 10).to_i
      name = @data.byteslice(at, 16).rstrip
      pos = at + 60
      stop = pos + size
      if name.start_with?("#1/")
        length = name.byteslice(3, 13).to_i
        name = @data.byteslice(pos, length).delete("\0")
        pos += length
      end
      [name, pos, stop - pos, stop + (size & 1), @data.byteslice(at + 16, 12).to_i]
    end

    def index
      return @index unless @index.nil?
      @index = {}
      return @index if @base + 8 >= @stop
      name, pos, size, = header(@base + 8)
      raise Error, "#{@name}: the archive has no index (run ranlib)" unless name.start_with?("__.SYMDEF")
      wide = name.start_with?("__.SYMDEF_64")
      word = wide ? 8 : 4
      form = wide ? "Q<" : "V"
      bytes = @data.byteslice(pos, word).unpack1(form)
      raise Error, "#{@name}: the archive's index is damaged" if bytes + 2 * word > size
      rows = @data.byteslice(pos + word, bytes).unpack("#{form}*")
      names = pos + 2 * word + bytes
      i = 0
      while i < rows.size
        at = names + rows[i]
        text = @data.byteslice(at, @data.index("\0", at) - at)
        @index[text] = @base + rows[i + 1] unless @index.key?(text)
        i += 2
      end
      @index
    end

    def each_member
      at = @base + 8
      while at < @stop
        name, _, _, following, = header(at)
        yield at unless name.start_with?("__.SYMDEF")
        at = following
      end
    end

    # Whether a member has Objective-C classes or categories, by its sections' names (-ObjC)
    def objc_member?(at)
      _, pos, size, = header(at)
      head = @data.byteslice(pos, 32)
      return false if size < 32 || !head.start_with?("\xcf\xfa\xed\xfe".b)
      heads = @data.byteslice(pos, 32 + head.byteslice(20, 4).unpack1("V"))
      heads.include?("__objc_classlist") || heads.include?("__objc_catlist")
    end

    def member(at)
      return nil if @read.key?(at)
      @read[at] = true
      name, pos, size, _, time = header(at)
      return nil if @data.byteslice(pos, 4) != "\xcf\xfa\xed\xfe".b && size < 32
      obj = MachObject.new("#{@name}(#{name})", @data, pos, size, time)
      obj.archive_member = true
      obj
    end
  end

  class MachSegment
    attr_accessor :name, :prot, :most, :sections, :addr, :size, :pos, :filesize, :flags, :starts

    def initialize(name, prot, flags = 0)
      @name = name
      @prot = prot
      @most = prot
      @flags = flags
      @sections = []
      @addr = 0
      @size = 0
      @pos = 0
      @filesize = 0
    end
  end

  class MachSection
    attr_accessor :segment, :name, :flags, :pieces, :addr, :size, :pos, :align, :rank, :index, :reserved1, :reserved2

    def initialize(segment, name, flags, rank)
      @segment = segment
      @name = name
      @flags = flags
      @rank = rank
      @pieces = []
      @addr = 0
      @size = 0
      @pos = 0
      @align = 1
      @index = 0
      @reserved1 = 0
      @reserved2 = 0
    end

    def zero? = [1, 0x12, 0xc].include?(@flags & 255)
  end
end

require_relative "nfld-macho-link"
require_relative "nfld-macho-partial"
