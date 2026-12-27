# The macOS linker's steps (scripts/nfld-macho.rb has what it reads and holds; docs/notes/nfld.md, "macOS").

module Nfld
  class MachLinker
    WEAK_LOOKUP = 0xfd  # (dyld's special places to look a name up: every image's weak definitions, every image, the program)
    FLAT_LOOKUP = 0xfe
    MAIN_PROGRAM = 0xff
    MODE_DWARF = 0x03000000
    HAS_LSDA = 0x40000000
    CONSTANT = %w[__got __const __cfstring __mod_init_func __mod_term_func __objc_classlist __objc_nlclslist __objc_catlist __objc_nlcatlist
                  __objc_protolist __objc_imageinfo].to_h { |n| [n, true] }.freeze
    # Input sections that go to another one of the output
    RENAMED = { "__TEXT,__StaticInit" => "__text", "__TEXT,__textcoal_nt" => "__text", "__TEXT,__literal4" => "__const", "__TEXT,__literal8" => "__const",
                "__TEXT,__literal16" => "__const", "__TEXT,__const_coal" => "__const", "__DATA,__datacoal_nt" => "__data" }.freeze
    TEXT_ORDER = { "__text" => 0, "__stubs" => 1, "__objc_stubs" => 2, "__gcc_except_tab" => 11, "__cstring" => 12, "__unwind_info" => 90, "__eh_frame" => 91 }.freeze

    def initialize(options)
      @o = options
      @program = options.kind == 2
      @base = @program ? 0x100000000 : 0
      @globals = {}
      @defined = []         # the symbols that a definition elsewhere may replace, each with its piece
      @objects = []
      @libraries = []   # archives and dynamic libraries in the order in which names are looked for
      @dylibs = []      # those that the output names
      @known = {}       # path -> what was read there
      @work = []        # undefined symbols to look for
      @errors = []
      @sections = []
      @by_name = {}
      @segments = []
      @got = []         # symbols
      @stubs = []
      @objc_stubs = []  # [symbol, its selector's reference (a MachPiece)]
      @imports = []     # [symbol, addend]
      @wide_addends = false
      @fixups = []      # what dyld writes at the start: [address, low word, high word without the distance to the next one]
      @boundaries = []  # section$start$...: [symbol, segment, section, whether its end]
      @fdes = []
      @personalities = []
      @selectors = {}
      @methods = {}
      @imageinfo = nil
      @start = MachPiece.new(nil, nil, 0, 0, 1) # the output's first byte
      @start.addr = @base
      @thread_start = 0
      @island_of = {}   # a piece of code -> the island after it
      @islands = []     # Island
      @sought = {}      # a file's path -> whether it is there
    end

    def link
      read_inputs
      resolve
      pass_on
      linker_names
      check_undefined
      settle
      coalesce
      merge_literals
      strip_dead if @o.dead_strip
      assign
      scan
      synthesize
      order unless @o.order_file.nil?
      layout
      place_islands
      check
      write
      write_dependencies unless @o.dependencies.nil?
    end

    def error(text)
      @errors << text
      check if @errors.size >= 20
    end

    def check
      raise Error, @errors.uniq.join("\nnfld: ") unless @errors.empty?
    end

    def warn(text)
      return error(text) if @o.fatal
      $stderr.puts "nfld: warning: #{text}" if @o.warn
    end

    # ---- the inputs

    def global(name)
      s = @globals[name]
      return s unless s.nil?
      @globals[name] = MachSymbol.new(name)
    end

    def read_inputs
      @o.inputs.each do |kind, what, how|
        path = case kind
               when :lib then find_library(what) || raise(Error, "cannot find -l#{what}")
               when :framework then find_framework(what) || raise(Error, "cannot find -framework #{what}")
               else what
               end
        read_file(path, how, true)
      end
      if !@o.loader.nil?
        file = MachDylib.new(@o.loader, @o.platform)
        raise Error, "cannot open #{@o.loader}" unless there?(@o.loader)
        data = File.binread(@o.loader)
        base, size = Nfld.mach_slice(@o.loader, data)
        file.read_binary(data, base, size)
        file.ordinal = MAIN_PROGRAM
        @libraries << file
      end
      @o.forced.each { |n| want(global(n), nil, false) }
      @o.reexported&.each_exact { |n| want(global(n), nil, false) }
      want(global(@o.entry), nil, false) if @program
      @o.aliases.each do |from, to|
        if from == :lookup then global(to).flat = true
        else want(global(from), nil, false)
        end
      end
    end

    # A path with the SDK in front, when it is there
    def in_sdk(path)
      return path if @o.sysroot.empty? || @o.sysroot == "/" || !path.start_with?("/")
      inside = @o.sysroot + path
      File.exist?(inside) ? inside : path
    end

    def find_library(name)
      dirs = @o.paths.map { |d| in_sdk(d) }
      dirs += [in_sdk("/usr/lib"), in_sdk("/usr/local/lib")] if @o.standard_paths
      exact = name.end_with?(".o") || name.end_with?(".dylib") || name.end_with?(".a")
      forms = exact ? [[name]] : [["lib#{name}.tbd", "lib#{name}.dylib", "lib#{name}.a"]]
      forms = [forms[0].first(2), forms[0].last(1)] if !exact && @o.dylibs_first
      forms.each do |files|
        dirs.each do |d|
          files.each do |f|
            path = File.join(d, f)
            return path if there?(path)
          end
        end
      end
      nil
    end

    def there?(path) = @sought[path] = File.file?(path)

    def find_framework(name)
      dirs = @o.framework_paths.map { |d| in_sdk(d) }
      dirs += [in_sdk("/Library/Frameworks"), in_sdk("/System/Library/Frameworks")] if @o.standard_paths
      dirs.each do |d|
        [".tbd", ""].each do |suffix|
          path = File.join(d, "#{name}.framework", name + suffix)
          return path if there?(path)
        end
      end
      nil
    end

    def read_file(path, how, explicit)
      raise Error, "cannot open #{path}" unless there?(path)
      real = File.realpath(path)
      if @known.key?(real)
        before = @known[real]
        before.how = how if before.is_a?(MachDylib) && before.how.nil?
        before.explicit = true if before.is_a?(MachDylib) && explicit
        return before unless how == :force || before.nil? # (an object file is given twice: an error of its symbols)
      end
      puts path if @o.trace
      if path.end_with?(".tbd")
        file = MachDylib.new(path, @o.platform)
        file.read_stub(File.binread(path))
        @known[real] = add_dylib(file, how, explicit)
        return file
      end
      data = File.binread(path)
      base, size = Nfld.mach_slice(path, data)
      magic = data.byteslice(base, 8)
      if magic == "!<arch>\n".b
        archive = MachArchive.new(path, data, base, size, File.mtime(path).to_i)
        archive.hidden = how == :hidden
        @known[real] = archive
        @libraries << archive
        load_all(archive, how == :force || @o.all_load) if how == :force || @o.all_load || @o.objc
        archive
      elsif size >= 16 && data.byteslice(base, 4) == "\xcf\xfa\xed\xfe".b && data.byteslice(base + 12, 4).unpack1("V") != 1
        file = MachDylib.new(path, @o.platform)
        file.read_binary(data, base, size)
        @known[real] = add_dylib(file, how, explicit)
      else
        add_object(MachObject.new(path, data, base, size, File.mtime(path).to_i), false)
        nil
      end
    end

    # Every member, or with -ObjC those that have classes or categories
    def load_all(archive, all)
      archive.each_member do |at|
        obj = archive.member(at) if all || archive.objc_member?(at)
        add_object(obj, archive.hidden) unless obj.nil?
      end
    end

    def add_dylib(file, how, explicit)
      same = @dylibs.find { |f| f.name == file.name }
      unless same.nil?
        same.explicit ||= explicit
        same.how ||= how
        return same
      end
      file.how = how
      file.explicit = explicit
      @dylibs << file
      @libraries << file
      seen = {}
      work = file.reexports.dup
      until work.empty? # (what the library passes on: at run time dyld follows this library to it)
        name = work.shift
        next if seen.key?(name)
        seen[name] = true
        other = passed_on(file, name)
        next if other.nil?
        file.tables.concat(other.tables)
        work.concat(other.reexports)
      end
      file
    end

    def passed_on(file, name)
      name = name.sub(/\A@(loader_path|executable_path|rpath)/) { File.dirname(file.path) }
      stub = name.sub(/\.dylib\z/, "") + ".tbd"
      path = [in_sdk(stub), in_sdk(name)].find { |f| there?(f) }
      if path.nil?
        warn("#{file.path} re-exports #{name}, which is not here")
        return nil
      end
      other = MachDylib.new(path, @o.platform)
      if path.end_with?(".tbd") then other.read_stub(File.binread(path))
      else
        data = File.binread(path)
        base, size = Nfld.mach_slice(path, data)
        other.read_binary(data, base, size)
      end
      other
    end

    def add_object(obj, hidden)
      puts obj.name if @o.trace && obj.archive_member
      obj.read
      unless obj.platforms.empty? || obj.platforms.include?(@o.platform)
        raise Unsupported, "#{obj.name}: an object for #{PLATFORM_ROWS[obj.platforms[0]]&.at(1) || "platform #{obj.platforms[0]}"}, not #{PLATFORM_ROWS[@o.platform][1]}"
      end
      @objects << obj
      obj.each_symbol do |i, type, number, desc, value|
        name = obj.symbol_name(i)
        if type & 1 == 0 # (the file's own)
          s = MachSymbol.new(name)
          s.obj = obj
          s.kept = desc & 0x20 != 0
          place(obj, s, type, number, value)
          s.kind = 4
          obj.symbols[i] = s
          next
        end
        s = global(name)
        obj.symbols[i] = s
        case type & 0x0e
        when 0
          if value == 0 then want(s, obj, desc & 0x40 != 0)
          else common(s, obj, value, 1 << (desc >> 8 & 15), type)
          end
        when 0x0e, 2 then define(s, obj, type, number, desc, value, hidden)
        else raise Unsupported, "#{obj.name}: symbol #{name} of type 0x#{type.to_s(16)}"
        end
      end
      obj.relate
      obj.options.each { |words| linked_with(words) }
      return if obj.imageinfo.nil?
      @imageinfo = @imageinfo.nil? ? obj.imageinfo : (@imageinfo & obj.imageinfo & 0x40) | (@imageinfo | obj.imageinfo) & ~0x40
    end

    # What an object file asks for: -lNAME or -framework NAME
    def linked_with(words)
      path = words[0] == "-framework" ? find_framework(words[1].to_s) : words[0].to_s.start_with?("-l") ? find_library(words[0][2..]) : nil
      return if path.nil?
      read_file(path, nil, false)
      @retry = true
    end

    def want(s, obj, weak)
      s.weak_ref = false unless weak
      s.user ||= obj
      return if s.kind != 0 || s.wanted
      s.wanted = true
      @work << s
    end

    def place(obj, s, type, number, value)
      if type & 0x0e == 2
        s.piece = nil
        s.value = value
        return
      end
      section = obj.sections[number - 1]
      if section.pieces.empty? # (a symbol of a section that goes: debug information, unwind tables)
        s.value = value - section.addr
        s.piece = MachPiece.new(obj, section, 0, 0, 1)
        s.piece.live = false
        return
      end
      s.piece = section.piece_at(value - section.addr)
      s.value = value - section.addr - s.piece.from
    end

    def common(s, obj, size, align, type)
      s.hidden = false if type & 0x10 == 0
      return if s.kind > 2
      s.size = size if s.kind != 2 || size > s.size
      s.align = align if s.kind != 2 || align > s.align
      s.kind = 2
      s.obj = obj
      s.dylib = nil
    end

    def define(s, obj, type, number, desc, value, hidden)
      weak = desc & 0x80 != 0
      apart = MachSymbol.new(nil)
      place(obj, apart, type, number, value)
      if !apart.piece.nil? && apart.value == 0
        apart.piece.names += 1
        @defined << s << apart.piece
      end
      # private to the output: said so, or a weak definition that every file allows to be (an inline function whose address is not used)
      s.hidden = false unless hidden || type & 0x10 != 0 || (weak && desc & 0x40 != 0)
      s.kept = true if desc & 0x20 != 0
      if s.kind == 4 && !weak
        return error("duplicate symbol #{s.name}: #{s.obj.nil? ? "the linker" : s.obj.name} and #{obj.name}")
      end
      return if s.kind >= 3 && weak
      s.kind = weak ? 3 : 4
      s.piece = apart.piece
      s.value = apart.value
      s.obj = obj
      s.dylib = nil
      s.alt = desc & 0x200 != 0
      s.tlv = !s.piece.nil? && s.piece.section.type == 0x13
    end

    # Looks each undefined name up in the libraries, in their order
    def resolve
      loop do
        until @work.empty?
          s = @work.shift
          s.wanted = false
          look_up(s) if s.kind == 0
        end
        break unless @retry
        @retry = false # (a file has brought more libraries)
        @globals.each_value { |s| want(s, s.user, true) if s.kind == 0 && (s.user || !s.weak_ref) }
      end
    end

    def look_up(s)
      @libraries.each do |lib|
        if lib.is_a?(MachDylib)
          flags = lib.flags(s.name)
          next if flags.nil?
          s.kind = 1
          s.dylib = lib
          s.weak_import = flags & 1 != 0
          s.tlv = flags & 2 != 0
          return
        end
        at = lib.index[s.name]
        next if at.nil?
        obj = lib.member(at)
        next if obj.nil?
        puts "#{s.name} forced load of #{obj.name}" if @o.why_load
        add_object(obj, lib.hidden)
        return if s.kind != 0
      end
      want(global("_objc_msgSend"), s.user, false) if s.name.start_with?("_objc_msgSend$") # (the call of a method: its stub is the linker's)
    end

    # What the output gives of its libraries as its own: whole ones (-sub_library), and names (-reexported_symbols_list, -alias)
    def pass_on
      @o.sub_libraries.each do |name|
        file = @dylibs.find { |f| File.basename(f.name)[/\A[^.]+/] == name }
        raise Error, "-sub_library #{name}: no such library in the link" if file.nil?
        file.how = :reexport
      end
      @passed = []
      list = @o.reexported
      @globals.each_value { |s| @passed << s if s.kind == 1 && list.match?(s.name) } unless list.nil?
      return if @program
      @o.aliases.each do |from, to|
        of = from == :lookup ? nil : @globals[from]
        next if of.nil? || of.kind != 1
        s = MachSymbol.new(to)
        s.kind = 1
        s.dylib = of.dylib
        s.original = of.name
        @passed << s
      end
    ensure
      @passed.each { |s| s.reexported = true }
    end

    # -alias: another name of a definition
    def name_aliases
      @o.aliases.each do |from, to|
        next if from == :lookup
        of = @globals[from]
        next if of.kind < 3
        s = global(to)
        s.kind = 4
        s.piece = of.piece
        s.value = of.value
        s.obj = of.obj
        s.hidden = false
      end
    end

    # The names that the linker defines
    def linker_names
      header = @program ? "__mh_execute_header" : @o.kind == 6 ? "__mh_dylib_header" : "__mh_bundle_header"
      [header, "___dso_handle"].each do |name|
        s = name == "__mh_execute_header" ? global(name) : @globals[name]
        next if s.nil? || s.kind > 1
        s.kind = 4
        s.piece = @start
        s.hidden = name != "__mh_execute_header"
      end
      name_aliases
      @globals.each_value do |s|
        next if s.kind != 0
        text = s.name
        next unless text.start_with?("section$start$", "section$end$", "segment$start$", "segment$end$")
        what, side, segment, section = text.split("$")
        s.kind = 4
        s.piece = MachPiece.new(nil, nil, 0, 0, 1)
        @boundaries << [s.piece, segment, what == "section" ? section : nil, side == "end"]
      end
    end

    def check_undefined
      @globals.each_value do |s|
        next if s.kind != 0 || (s.user.nil? && s.weak_ref) || s.name.start_with?("_objc_msgSend$")
        if s.flat || @o.undefined == :dynamic
          s.flat = true
          next
        end
        if @o.undefined == :warn
          warn("undefined symbol #{s.name}#{s.user.nil? ? "" : ", used in #{s.user.name}"}")
          s.flat = true
        elsif s.name == @o.entry && s.user.nil? then error("undefined symbol #{s.name}: the program has no entry")
        else error("undefined symbol #{s.name}#{s.user.nil? ? " (-u)" : ", used in #{s.user.name}"}")
        end
      end
      check
    end

    # Which names others see, and which libraries the output names
    def settle
      list = @o.exported
      hide = @o.unexported
      @globals.each_value do |s|
        if s.kind == 1
          s.dylib.used = true
          s.dylib.strong = true unless s.weak_ref
        end
        next if s.kind < 2
        error("#{s.name}: a weak definition that others see (-no_weak_exports)") if @o.no_weak_exports && s.kind == 3 && !s.hidden
        s.hidden = true if (!list.nil? && !list.match?(s.name) && s.name != "__mh_execute_header") || (!hide.nil? && hide.match?(s.name))
      end
      @dylibs.select! { |f| f.used || f.how == :needed || f.how == :reexport || (f.explicit && !@o.dead_dylibs) || f.name == "/usr/lib/libSystem.B.dylib" }
      @dylibs.reject! { |f| f.name == @o.install_name }
      @dylibs.each_with_index { |f, i| f.ordinal = i + 1 }
      raise Unsupported, "more than 252 dynamic libraries" if @dylibs.size > 252
    end

    # ---- the pieces

    # A weak definition that another file's replaced goes, and what refers to its section goes to the other one.
    def coalesce
      @defined.each_slice(2) { |s, piece| piece.names -= 1 unless s.piece.equal?(piece) }
      @defined.each_slice(2) do |s, piece|
        next if s.piece.equal?(piece) || piece.names > 0 || !piece.live || s.piece.nil? || s.value != 0
        piece.live = false
        piece.twin = s.piece
        piece.unwind&.each { |u| u[4].piece.live = false if !u[4].nil? && !u[4].piece.nil? && u[4].piece.section&.name == "__gcc_except_tab" }
      end
    end

    # Equal strings, and equal constants of 4, 8 and 16 bytes, are there once.
    def merge_literals
      kinds = {}
      @objects.each do |obj|
        obj.sections.each do |s|
          next unless s.type == 2 || s.type == 3 || s.type == 4 || s.type == 14
          taken = (kinds["#{s.segment},#{s.name}"] ||= {})
          s.pieces.each do |piece|
            next unless piece.live && piece.rels.nil?
            text = obj.data.byteslice(s.pos + piece.from, piece.size)
            first = taken[text]
            if first.nil? then taken[text] = piece
            else
              first.align = piece.align if piece.align > first.align
              piece.live = false
              piece.twin = first
            end
          end
        end
      end
    end

    # The piece that a symbol is in
    def home(s)
      piece = s.piece
      return piece if piece.nil? || piece.twin.nil?
      piece = piece.twin until piece.twin.nil?
      s.piece = piece
    end

    def address(s)
      piece = s.piece
      return s.value if piece.nil?
      piece = home(s) unless piece.twin.nil?
      piece.addr + s.value
    end

    # -dead_strip: what the entry, the names that others see and the constructors reach
    def strip_dead
      work = []
      @globals.each_value do |s|
        next if s.kind < 2
        seen = !s.hidden && (!@program || @o.export_dynamic || !@o.exported.nil?)
        reach(s, work) if seen || s.kept || s.name == @o.entry || @o.forced.include?(s.name)
      end
      @objects.each do |obj|
        obj.symbols.each { |s| reach(s, work) if !s.nil? && s.kept }
        obj.sections.each do |s|
          next unless s.flags & 0x10000000 != 0 || [9, 10, 0x15, 0x16].include?(s.type) || s.name == "__interpose"
          s.pieces.each { |piece| mark(piece, work) }
        end
      end
      until work.empty?
        piece = work.pop
        rels = piece.rels
        i = 2
        while !rels.nil? && i < rels.size
          reach(rels[i], work)
          i += 5
        end
        piece.unwind&.each do |u|
          reach(u[3], work) unless u[3].nil?
          reach(u[4], work) unless u[4].nil?
        end
        piece.fde&.each do |fde|
          reach(fde.cie.personality, work) unless fde.cie.personality.nil?
          reach(fde.lsda, work) unless fde.lsda.nil?
        end
      end
      @objects.each { |obj| obj.sections.each { |s| s.pieces.each { |piece| piece.live = false unless piece.marked } } }
      @globals.each_value { |s| s.kind = 0 if s.kind == 2 && !s.kept }
    end

    def reach(s, work)
      s.kept = true
      mark(home(s), work) unless s.piece.nil?
    end

    def mark(piece, work)
      return if piece.marked || !piece.live
      piece.marked = true
      work << piece
    end

    # ---- the output sections

    def output(segment, name, flags)
      renamed = @o.renames["#{segment},#{name}"]
      if renamed.nil?
        name = RENAMED["#{segment},#{name}"] || name
        segment = "__DATA_CONST" if segment == "__DATA" && @o.data_const && CONSTANT.key?(name)
      end
      from = segment
      segment, name = renamed unless renamed.nil?
      segment = @o.segment_renames[segment] || segment
      raise Unsupported, "a section renamed from #{from} to #{segment}" if (from == "__TEXT") != (segment == "__TEXT")
      key = "#{segment},#{name}"
      out = @by_name[key]
      if out.nil?
        type = flags & 255
        type = 0 if [3, 4, 14].include?(type) && name == "__const" # (constants of several sizes)
        flags = flags & 0x90000400 | type
        rank = if segment == "__TEXT" then TEXT_ORDER[name] || 10
               elsif type == 0x11 then 50
               elsif type == 0x12 then 60
               elsif type == 1 || type == 0xc then 70
               else name == "__got" ? 0 : 10
               end
        out = MachSection.new(segment, name, flags, rank)
        @by_name[key] = out
        @sections << out
      else out.flags |= flags & 0x90000400
      end
      out
    end

    def put(out, piece)
      piece.out = out
      out.pieces << piece
      out.align = piece.align if piece.align > out.align
    end

    def own(segment, name, flags, size, align, data = nil)
      piece = MachPiece.new(nil, nil, 0, size, align)
      piece.data = data
      put(output(segment, name, flags), piece)
      piece
    end

    def assign
      unless @o.init.nil?
        own("__DATA", "__mod_init_func", 9, 8, 8).rels = [0, 0x30, @globals[@o.init], 0, nil]
      end
      @objects.each do |obj|
        obj.sections.each do |s|
          next if s.pieces.empty? || s.pieces.none?(&:live)
          out = output(s.segment, s.name, s.flags)
          raise Unsupported, "section #{s.segment},#{s.name} is empty in one file and not in another" if out.zero? != s.zero?
          s.pieces.each { |piece| put(out, piece) if piece.live }
        end
      end
      @globals.each_value do |s|
        next if s.kind != 2
        s.piece = own("__DATA", "__common", 1, s.size, s.align)
        s.value = 0
      end
      @o.sections.each do |segment, name, path|
        raise Error, "cannot open #{path}" unless there?(path)
        data = File.binread(path)
        own(segment, name, 0, data.bytesize, 1, data)
      end
      own("__DATA", "__objc_imageinfo", 0x10000000, 8, 4, [0, @imageinfo].pack("VV")) unless @imageinfo.nil?
    end

    # ---- what the relocations need

    # Whether dyld decides what the name is: a library's, or a weak definition that other images can have too
    # (-interposable, -flat_namespace: or any that the others see)
    def bound?(s) = s.kind < 2 || (!s.hidden && (s.kind == 3 || @o.interposable || @o.flat) && !s.piece.equal?(@start))

    def need_got(s)
      return if s.got >= 0
      s.got = @got.size
      @got << s
    end

    def need_stub(s)
      return if s.stub >= 0
      need_got(s)
      s.stub = @stubs.size
      @stubs << s
    end

    def scan
      @sections.dup.each do |out|
        out.pieces.dup.each do |piece|
          rels = piece.rels
          next if rels.nil?
          i = 0
          n = rels.size
          while i < n
            s = rels[i + 2]
            case rels[i + 1] & 15
            when 2
              if s.kind == 0 && s.name.start_with?("_objc_msgSend$") then need_objc_stub(s)
              elsif bound?(s) then need_stub(s)
              end
            when 3, 4 then error("#{piece.obj.name}(#{piece.section.name}): the address of #{s.name}, which is another image's, needs an object compiled for it") if bound?(s) && s.kind < 2
            when 5, 6, 8, 9 then need_got(s) if bound?(s) || s.piece.nil?
            when 7 then need_got(s)
            end
            i += 5
          end
        end
      end
      scan_unwind
    end

    # A call of _objc_msgSend$NAME: the stub loads the selector NAME, which has a string and a reference that the runtime can change.
    def need_objc_stub(s)
      return if s.objc_stub >= 0
      name = s.name.byteslice(14, s.name.bytesize)
      text = @selectors[name]
      if text.nil?
        string = own("__TEXT", "__objc_methname", 2, name.bytesize + 1, 1, name + "\0")
        text = own("__DATA", "__objc_selrefs", 0x10000005, 8, 8, "\0".b * 8)
        to = MachSymbol.new(nil)
        to.kind = 4
        to.piece = string
        text.rels = [0, 0x30, to, 0, nil]
        @selectors[name] = text
      end
      need_got(@globals["_objc_msgSend"])
      s.objc_stub = @objc_stubs.size
      @objc_stubs << [s, text]
    end

    # The functions' unwind information that stays, and the records of __eh_frame that some of it needs
    def scan_unwind
      functions = @sections.select { |out| out.segment == "__TEXT" && out.flags & 0x80000400 != 0 }
      @unwound = false
      cies = {}
      functions.each do |out|
        out.pieces.each do |piece|
          next if piece.unwind.nil?
          @unwound = true
          piece.unwind.sort_by!(&:first)
          piece.unwind.each { |u| personality(u[3]) unless u[3].nil? }
          piece.fde&.each do |fde|
            @fdes << fde
            fde.cie.used = true
            cies[fde.cie] = true
            need_got(fde.cie.personality) unless fde.cie.personality.nil?
          end
        end
      end
      @cies = cies.keys
      raise Unsupported, "more than three personality functions" if @personalities.size > 3
    end

    def personality(s)
      s = @globals[s.name] || s unless s.name.nil?
      at = @personalities.index { |p| p.equal?(s) }
      return at + 1 unless at.nil?
      need_got(s)
      @personalities << s
      @personalities.size
    end

    def synthesize
      @stub_piece = own("__TEXT", "__stubs", 0x80000408, 12 * @stubs.size, 4) unless @stubs.empty?
      @objc_piece = own("__TEXT", "__objc_stubs", 0x80000400, 32 * @objc_stubs.size, 32) unless @objc_stubs.empty?
      @got_piece = own("__DATA", "__got", 6, 8 * @got.size, 8) unless @got.empty?
      unless @fdes.empty?
        at = 0
        (@cies + @fdes).each do |r|
          r.addr = at
          at += r.size
        end
        @eh_piece = own("__TEXT", "__eh_frame", 0, at, 8)
      end
      @unwind_piece = own("__TEXT", "__unwind_info", 0, 0, 4) if @unwound
    end

    # -order_file: the pieces with the names that it has come first in their sections, in its order. A line: [arm64:][file.o:]name
    def order
      raise Error, "cannot open #{@o.order_file}" unless there?(@o.order_file)
      wanted = {} # a name -> [its file or nil, its line] each
      File.read(@o.order_file).split("\n").each_with_index do |line, i|
        line = line.sub(/\s#.*/, "").strip
        next if line.empty? || line.start_with?("#", "\"") # (strings are in no order that one can ask for)
        arch, rest = line.split(":", 2)
        unless rest.nil? || !%w[arm64 arm64e x86_64 x86_64h i386 armv7 armv7s].include?(arch)
          next if arch != "arm64"
          line = rest
        end
        file = line[/\A[^:\s]+\.o(?=:)/]
        line = line[file.size + 1..] unless file.nil?
        (wanted[line] ||= []) << [file, i]
      end
      ranks = {}
      @objects.each do |obj|
        short = File.basename(obj.name).delete_suffix(")").split("(").last
        obj.symbols.each do |s|
          next if s.nil? || s.name.nil? || s.piece.nil? || !s.obj.equal?(obj) || !wanted.key?(s.name)
          line = wanted[s.name].find { |file, _| file.nil? || file == short }
          next if line.nil?
          piece = home(s)
          ranks[piece] = line[1] if !ranks.key?(piece) || line[1] < ranks[piece]
        end
      end
      return if ranks.empty?
      @sections.each do |out|
        first, rest = out.pieces.partition { |piece| ranks.key?(piece) }
        out.pieces = first.sort_by { |piece| ranks[piece] } + rest unless first.empty?
      end
    end

    # ---- branches of more than 128 MB: they go to an island, code of nfld's own after each 64 MB

    class Island
      attr_reader :piece, :entries, :places

      def initialize(piece)
        @piece = piece
        @entries = [] # [symbol, addend] each, of 12 bytes
        @places = {}  # an entry -> its number
      end
    end

    REACH = 0x8000000
    ISLAND_EVERY = 0x4000000

    # What is in an island depends on the addresses, and these on the islands' sizes: again until no island grows.
    def place_islands
      loop do
        code = @sections.select { |out| out.segment == "__TEXT" && out.flags & 0x80000400 != 0 && out.size > 0 }
        return if code.empty? || code.map { |out| out.addr + out.size }.max - code.map(&:addr).min < REACH
        grown = false
        code.each { |out| out.pieces.dup.each { |piece| grown = true if !piece.rels.nil? && far_branches(piece) } }
        return unless grown
        layout
      end
    end

    def far_branches(piece)
      rels = piece.rels
      grown = false
      i = 0
      while i < rels.size
        if rels[i + 1] & 15 == 2
          v = target(rels[i + 2]) + rels[i + 3] - piece.addr - rels[i]
          if v < -REACH || v >= REACH
            island = island_after(piece)
            key = [rels[i + 2], rels[i + 3]]
            unless island.places.key?(key)
              island.places[key] = island.entries.size
              island.entries << key
              island.piece.size = 12 * island.entries.size
              grown = true
            end
          end
        end
        i += 5
      end
      grown
    end

    def island_after(piece)
      found = @island_of[piece]
      return found unless found.nil?
      pieces = []
      waiting = []
      room = 0
      out = piece.out
      out.pieces.each do |code|
        pieces << code
        waiting << code
        room += code.size
        next if room < ISLAND_EVERY
        pieces << put_island(out, waiting)
        waiting = []
        room = 0
      end
      pieces << put_island(out, waiting) unless waiting.empty?
      out.pieces = pieces
      @island_of[piece]
    end

    def put_island(out, pieces)
      piece = MachPiece.new(nil, nil, 0, 0, 4)
      piece.out = out
      made = Island.new(piece)
      @islands << made
      pieces.each { |code| @island_of[code] = made }
      piece
    end

    def target(s) = s.objc_stub >= 0 ? @objc_piece.addr + 32 * s.objc_stub : s.stub >= 0 ? @stub_piece.addr + 12 * s.stub : address(s)

    # ---- addresses

    def layout
      @sections = @sections.each_with_index.sort_by { |out, i| out.rank * 0x100000 + i }.map(&:first)
      names = ["__TEXT", "__DATA_CONST", "__DATA"] | @sections.map(&:segment)
      @segments = []
      @segments << MachSegment.new("__PAGEZERO", 0) if @program
      names.each do |name|
        segment = MachSegment.new(name, name == "__TEXT" ? 5 : 3, name == "__DATA_CONST" ? 0x10 : 0)
        segment.sections = @sections.select { |out| out.segment == name }
        segment.most, segment.prot = @o.segprots[name] if @o.segprots.key?(name)
        @segments << segment unless segment.sections.empty? && name != "__TEXT"
      end
      @linkedit = MachSegment.new("__LINKEDIT", 1)
      @segments << @linkedit
      @sections = @segments.flat_map(&:sections)
      raise Unsupported, "more than 255 sections" if @sections.size > 255
      @sections.each_with_index do |out, i|
        out.index = i + 1
        align = @o.section_aligns["#{out.segment},#{out.name}"]
        out.align = align if !align.nil? && align > out.align
      end
      threads = @sections.select { |out| [0x11, 0x12].include?(out.flags & 255) }
      align = threads.map(&:align).max
      threads.each { |out| out.align = align } # (each thread's copy has them one after the other)
      addr = @base
      pos = 0
      @segments.each do |segment|
        if segment.name == "__PAGEZERO"
          segment.size = @base
          next
        end
        segment.addr = addr
        segment.pos = pos
        break if segment.equal?(@linkedit)
        at = 0
        at = 32 + load_commands.bytesize + [@o.headerpad, @o.max_names ? 1024 * @dylibs.size : 0].max if segment.name == "__TEXT"
        at = Nfld.align(at, MACH_PAGE) if @o.encrypted && segment.name == "__TEXT" # (the commands are not encrypted)
        filled = at
        segment.sections.each do |out|
          at = Nfld.align(at, out.align)
          out.addr = addr + at
          out.pos = pos + at
          at = place_pieces(out) - addr
          filled = at unless out.zero?
        end
        segment.size = Nfld.align(at, MACH_PAGE)
        segment.filesize = Nfld.align(filled, MACH_PAGE)
        segment.filesize = 0 if segment.sections.all?(&:zero?) && segment.name != "__TEXT"
        addr += segment.size
        pos += segment.filesize
      end
      @thread_start = threads.empty? ? 0 : threads[0].addr
      @boundaries.each { |piece, segment, section, last| set_boundary(piece, segment, section, last) }
    end

    # Gives a section's pieces their addresses; the end of the last one
    def place_pieces(out)
      at = out.addr
      out.pieces.each do |piece|
        at = Nfld.align(at, piece.align)
        piece.addr = at
        piece.size = unwind_info(false).bytesize if piece.equal?(@unwind_piece) # (the code has its addresses: it is before this)
        at += piece.size
      end
      out.size = at - out.addr
      at
    end

    def set_boundary(piece, segment, section, last)
      what = section.nil? ? @segments.find { |s| s.name == segment } : @by_name["#{segment},#{section}"] || @by_name["__DATA_CONST,#{section}"]
      piece.addr = what.nil? ? @base : what.addr + (last ? what.size : 0)
    end

    # ---- the output

    def write
      code_end = @linkedit.pos
      @out = "\0".b * code_end
      @sections.each do |out|
        next if out.zero?
        out.pieces.each { |piece| write_piece(out, piece) if piece.size > 0 }
      end
      write_own
      check
      tail = linkedit(code_end)
      @linkedit.filesize = tail.bytesize
      @linkedit.size = Nfld.align(tail.bytesize, MACH_PAGE)
      @signature = nil
      if @o.sign
        tail << "\0".b * (Nfld.align(code_end + tail.bytesize, 16) - code_end - tail.bytesize)
        @signature = [code_end + tail.bytesize, signature_size(code_end + tail.bytesize)]
        @linkedit.filesize = tail.bytesize + @signature[1]
        @linkedit.size = Nfld.align(@linkedit.filesize, MACH_PAGE)
      end
      @id = nil
      heads = header
      @out[0, heads.bytesize] = heads
      @out << tail
      @pages = (0...(@out.bytesize + 4095) / 4096).map { |i| page_hash(i) }
      if @o.uuid # (a hash of the pages' hashes: the same inputs have the same one)
        id = Digest::SHA256.digest(@pages.join).byteslice(0, 16)
        id.setbyte(6, id.getbyte(6) & 15 | 0x40)
        id.setbyte(8, id.getbyte(8) & 63 | 0x80)
        @out[@id_at, 16] = id
        [@id_at / 4096, (@id_at + 15) / 4096].uniq.each { |i| @pages[i] = page_hash(i) }
      end
      @out << signature unless @signature.nil?
      File.delete(@o.out) if File.file?(@o.out) || File.symlink?(@o.out) # (the kernel remembers a file's signature)
      File.binwrite(@o.out, @out)
      File.chmod(0o755, @o.out) if File.file?(@o.out)
      write_map unless @o.map.nil?
    end

    # -dependency_info, which Xcode reads: this linker's name, the files that were read, those that were looked for, and the output
    def write_dependencies
      read, absent = @sought.keys.sort.partition { |path| @sought[path] }
      text = "\0nfld\0".b
      read.each { |path| text << "\x10" << path.b << "\0" }
      absent.each { |path| text << "\x11" << path.b << "\0" }
      text << "\x40" << @o.out.b << "\0"
      File.binwrite(@o.dependencies, text)
    end

    def put32(at, v)
      @out.bytesplice(at, 4, [v & 0xffffffff].pack("V"))
    end

    def put64(at, v)
      @out.bytesplice(at, 8, [v & 0xffffffffffffffff].pack("Q<"))
    end

    def word(at) = @out.getbyte(at) | @out.getbyte(at + 1) << 8 | @out.getbyte(at + 2) << 16 | @out.getbyte(at + 3) << 24

    def write_piece(out, piece)
      at = out.pos + piece.addr - out.addr
      if !piece.data.nil? then @out[at, piece.size] = piece.data
      elsif !piece.section.nil? then @out[at, piece.size] = piece.obj.data.byteslice(piece.section.pos + piece.from, piece.size)
      end
      rels = piece.rels
      return if rels.nil?
      i = 0
      n = rels.size
      while i < n
        apply(piece, at + rels[i], piece.addr + rels[i], rels[i + 1], rels[i + 2], rels[i + 3], rels[i + 4])
        i += 5
      end
    end

    def where(piece) = "#{piece.obj.nil? ? "the linker" : piece.obj.name}(#{piece.section&.name})"

    def got_slot(s) = @got_piece.addr + 8 * s.got

    def apply(piece, at, place, type, s, addend, from)
      case type & 15
      when 0 then apply_pointer(piece, at, place, type >> 4, s, addend, from)
      when 2 # BRANCH26
        v = target(s) + addend - place
        if v < -REACH || v >= REACH
          island = @island_of[piece]
          raise Unsupported, "#{where(piece)}: a branch of more than 128 MB" if island.nil? # (one from outside of __TEXT)
          v = island.piece.addr + 12 * island.places[[s, addend]] - place
        end
        put32(at, word(at) & 0xfc000000 | v >> 2 & 0x3ffffff)
      when 3 then put_page(at, place, address(s) + addend) # PAGE21
      when 4 then put_low(piece, at, address(s) + addend, s) # PAGEOFF12
      when 5, 8 then put_page(at, place, s.got >= 0 ? got_slot(s) : address(s) + addend) # GOT_LOAD_PAGE21, TLVP_LOAD_PAGE21
      when 6, 9 # GOT_LOAD_PAGEOFF12, TLVP_LOAD_PAGEOFF12: ldr x, [x, slot] -> add x, x, #low
        if s.got >= 0 then put_low(piece, at, got_slot(s), s)
        else put32(at, 0x91000000 | word(at) & 0x3ff | (address(s) + addend & 0xfff) << 10)
        end
      when 7 # POINTER_TO_GOT
        type >> 4 == 3 ? put64(at, got_slot(s) + addend) : put32(at, got_slot(s) + addend - place)
      else raise Unsupported, "#{where(piece)}: relocation type #{type & 15}"
      end
    end

    def put_page(at, place, to)
      v = (to >> 12) - (place >> 12)
      put32(at, word(at) & 0x9f00001f | (v & 3) << 29 | (v >> 2 & 0x7ffff) << 5)
    end

    def put_low(piece, at, to, s)
      w = word(at)
      scale = 0
      if w & 0x3b000000 == 0x39000000 # (a load or store: its immediate is in units of what it moves)
        scale = w >> 30
        scale = 4 if scale == 0 && w & 0x04800000 == 0x04800000
      end
      low = to & 0xfff
      error("#{where(piece)}: a load or store of #{s.name || "a local symbol"}, which is not at a multiple of #{1 << scale}") if low & (1 << scale) - 1 != 0
      put32(at, w & 0xffc003ff | low >> scale << 10)
    end

    def apply_pointer(piece, at, place, length, s, addend, from)
      unless from.nil? # (a difference)
        v = address(s) + addend - address(from)
        return length == 3 ? put64(at, v) : put32(at, v)
      end
      to = s.piece.nil? ? nil : home(s)
      thread = !to.nil? && !to.out.nil? && [0x11, 0x12].include?(to.out.flags & 255) && piece.out.flags & 255 == 0x13
      return put64(at, address(s) + addend - @thread_start) if thread # (a thread-local variable's place in each thread's copy)
      if length != 3
        raise Unsupported, "#{where(piece)}: an address of 32 bits" if !to.nil? || bound?(s)
        return put32(at, address(s) + addend)
      end
      pointer(piece, at, place, s, addend)
    end

    # A pointer in data, which dyld binds, or moves with the image
    def pointer(piece, at, place, s, addend)
      if bound?(s)
        fixup(piece, place, *import(s, addend))
      elsif s.piece.nil? then put64(at, s.value + addend) # (an absolute value)
      else
        to = address(s) + addend - @base
        high = to >> 56 & 255 # (a tag in the top byte)
        fixup(piece, place, to & 0xffffffff, to >> 32 & 15 | high << 4)
      end
    end

    def fixup(piece, place, low, high)
      if piece&.out&.segment == "__TEXT" || place & 3 != 0
        return error("#{piece.nil? ? "the linker" : where(piece)}: a pointer #{place & 3 == 0 ? "in __TEXT, which is read-only" : "that is not at a multiple of 4"}")
      end
      @fixups << [place, low, high]
    end

    # The words of a pointer that dyld binds: the import's number and a small addend
    def import(s, addend)
      s.import ||= {}
      small = addend >= 0 && addend < 256
      key = small ? 0 : addend
      number = s.import[key]
      if number.nil?
        number = @imports.size
        raise Unsupported, "more than 16 million imports" if number > 0xffffff
        s.import[key] = number
        @imports << [s, key]
        @wide_addends = true if key != 0
      end
      [number | (small ? addend << 24 : 0), 0x80000000]
    end

    def write_own
      at = @got_piece.nil? ? 0 : position(@got_piece)
      @got.each_with_index { |s, i| pointer(@got_piece, at + 8 * i, @got_piece.addr + 8 * i, s, 0) }
      @stubs.each_with_index do |s, i| # adrp x16, slot; ldr x16, [x16, #slot]; br x16
        place = @stub_piece.addr + 12 * i
        at = position(@stub_piece) + 12 * i
        load(at, place, 16, got_slot(s))
        put32(at + 8, 0xd61f0200)
      end
      @objc_stubs.each_with_index do |(_, reference), i| # (the selector in x1, then _objc_msgSend)
        place = @objc_piece.addr + 32 * i
        at = position(@objc_piece) + 32 * i
        load(at, place, 1, reference.addr)
        load(at + 8, place + 8, 16, got_slot(@globals["_objc_msgSend"]))
        put32(at + 16, 0xd61f0200)
        3.times { |k| put32(at + 20 + 4 * k, 0xd4200020) }
      end
      @islands.each do |island| # adrp x16, page; add x16, x16, #low; br x16
        island.entries.each_with_index do |(s, addend), i|
          place = island.piece.addr + 12 * i
          at = position(island.piece) + 12 * i
          to = target(s) + addend
          put32(at, Nfld.adrp(16, to, place))
          put32(at + 4, 0x91000210 | (to & 0xfff) << 10)
          put32(at + 8, 0xd61f0200)
        end
      end
      write_eh_frame unless @eh_piece.nil?
      return if @unwind_piece.nil?
      text = unwind_info(true)
      raise Error, "internal: the unwind table changed its size" if text.bytesize != @unwind_piece.size
      @out[position(@unwind_piece), text.bytesize] = text
    end

    def load(at, place, reg, slot)
      put32(at, Nfld.adrp(reg, slot, place))
      put32(at + 4, 0xf9400000 | (slot & 0xfff) >> 3 << 10 | reg << 5 | reg)
    end

    def position(piece) = piece.out.pos + piece.addr - piece.out.addr

    def write_eh_frame
      base = @eh_piece.addr
      start = position(@eh_piece)
      @cies.each do |cie|
        @out[start + cie.addr, cie.size] = cie.obj.data.byteslice(cie.pos, cie.size)
        next if cie.personality.nil?
        put32(start + cie.addr + cie.personality_at, got_slot(cie.personality) - (base + cie.addr + cie.personality_at))
      end
      @fdes.each do |fde|
        at = start + fde.addr
        @out[at, fde.size] = fde.obj.data.byteslice(fde.pos, fde.size)
        put32(at + 4, fde.addr + 4 - fde.cie.addr)
        put_distance(at + 8, fde.cie.width, address(fde.function) + fde.offset - (base + fde.addr + 8))
        next if fde.lsda.nil?
        put_distance(at + fde.lsda_at, fde.cie.lsda_width, address(fde.lsda) + fde.lsda_add - (base + fde.addr + fde.lsda_at))
      end
    end

    def put_distance(at, width, v) = width == 8 ? put64(at, v) : put32(at, v)

    # ---- __unwind_info: the functions' compact unwind encodings, by address

    # Rows of [function's place in the image, encoding, LSDA's place or nil]; a function like the one before it needs none
    def unwind_rows
      rows = []
      last = nil
      stop = 0
      @sections.each do |out|
        next unless out.segment == "__TEXT" && out.flags & 0x80000400 != 0 && out.flags & 255 != 8 && out.name != "__objc_stubs"
        out.pieces.each do |piece|
          next if piece.size == 0
          start = piece.addr - @base
          stop = start + piece.size
          list = piece.unwind
          if list.nil?
            rows << [start, 0, nil] if last != 0
            last = 0
            next
          end
          list.each do |place, _, encoding, person, lsda, extra|
            encoding |= personality(person) << 28 unless person.nil?
            if encoding >> 24 & 15 == 3
              raise Unsupported, "__eh_frame of more than 16 MB" if extra.addr > 0xffffff
              encoding = MODE_DWARF | extra.addr
              rows << [start + place, encoding, nil]
              last = nil
              next
            end
            next if lsda.nil? && encoding == last
            encoding |= HAS_LSDA unless lsda.nil?
            rows << [start + place, encoding, lsda.nil? ? nil : address(lsda) + extra - @base]
            last = lsda.nil? ? encoding : nil
          end
        end
      end
      [rows, stop]
    end

    # The table; last: every address is known (before, only its size is right)
    def unwind_info(last)
      rows, stop = unwind_rows
      pages = [] # [first row, rows, encodings]
      i = 0
      while i < rows.size
        first = i
        encodings = {}
        while i < rows.size && rows[i][0] - rows[first][0] < 0x1000000
          known = encodings.key?(rows[i][1])
          break if 12 + 4 * (i - first + 1) + 4 * (encodings.size + (known ? 0 : 1)) > 4096 || (!known && encodings.size == 255)
          encodings[rows[i][1]] = encodings.size unless known
          i += 1
        end
        pages << [first, i - first, encodings]
      end
      lsdas = rows.reject { |r| r[2].nil? }
      index = 28 + 4 * @personalities.size
      lsda_at = index + 12 * (pages.size + 1)
      at = lsda_at + 8 * lsdas.size
      out = [1, 28, 0, 28, @personalities.size, index, pages.size + 1].pack("V*")
      @personalities.each { |s| out << [last ? got_slot(s) - @base : 0].pack("V") }
      body = "".b
      seen = 0
      pages.each do |first, count, encodings|
        start = rows[first][0]
        out << [start, at + body.bytesize, lsda_at + 8 * seen].pack("VVV")
        body << [3, 12, count, 12 + 4 * count, encodings.size].pack("Vvvvv")
        body << (0...count).map { |k| rows[first + k][0] - start | encodings[rows[first + k][1]] << 24 }.pack("V*")
        body << encodings.keys.pack("V*")
        count.times { |k| seen += 1 unless rows[first + k][2].nil? }
      end
      out << [stop, 0, lsda_at + 8 * lsdas.size].pack("VVV")
      lsdas.each { |r| out << [r[0], last ? r[2] : 0].pack("VV") }
      out << body
    end

    # ---- __LINKEDIT

    def linkedit(pos)
      tail = "".b
      @parts = {}
      add = lambda do |name, text| # (each follows the one before it, or strip and install_name_tool refuse the file)
        @parts[name] = [pos + tail.bytesize, text.bytesize]
        tail << text
      end
      add.(:fixups, padded(chained_fixups))
      add.(:exports, padded(exports_trie))
      add.(:functions, @o.function_starts ? function_starts : "")
      add.(:data, "")
      symtab, strtab = symbol_table
      add.(:symtab, symtab)
      add.(:indirect, indirect_symbols)
      add.(:strtab, strtab)
      tail
    end

    # The pointers of each segment as a chain in each page, the names that dyld looks up, and where the chains start
    def chained_fixups
      names = "\0".b
      entries = "".b
      @imports.each do |s, addend|
        ordinal = if s.kind == 3 || (s.kind == 1 && s.weak_import) then WEAK_LOOKUP
                  elsif s.kind == 0 || s.flat || @o.flat then FLAT_LOOKUP
                  else s.kind == 1 ? s.dylib.ordinal : 0 # (this image)
                  end
        raise Unsupported, "more than 8 MB of imported names" if names.bytesize >= 1 << 23
        entries << [ordinal | (s.weak_ref && s.kind < 2 ? 0x100 : 0) | names.bytesize << 9].pack("V")
        entries << [addend].pack("l<") if @wide_addends
        names << s.name << "\0"
      end
      @fixups.sort_by!(&:first)
      starts = [@segments.size].pack("V") + "\0".b * (4 * @segments.size)
      k = 0
      @segments.each_with_index do |segment, number|
        next if segment.name == "__PAGEZERO" || segment.equal?(@linkedit)
        first = k
        k += 1 while k < @fixups.size && @fixups[k][0] < segment.addr + segment.size
        next if first == k
        count = (@fixups[k - 1][0] - segment.addr) / MACH_PAGE + 1
        pages = Array.new(count, 0xffff)
        (first...k).each do |i|
          place, low, high = @fixups[i]
          page = (place - segment.addr) / MACH_PAGE
          pages[page] = (place - segment.addr) % MACH_PAGE if pages[page] == 0xffff
          following = i + 1 < k && (@fixups[i + 1][0] - segment.addr) / MACH_PAGE == page ? (@fixups[i + 1][0] - place) / 4 : 0
          at = segment.pos + place - segment.addr
          put32(at, low)
          put32(at + 4, high | following << 19)
        end
        starts << "\0".b * (Nfld.align(starts.bytesize, 8) - starts.bytesize)
        starts[4 + 4 * number, 4] = [starts.bytesize].pack("V")
        starts << [22 + 2 * count, MACH_PAGE, 6, segment.addr - @base, 0, count].pack("VvvQ<Vv") << pages.pack("v*")
      end
      starts << "\0".b * (Nfld.align(starts.bytesize, 8) - starts.bytesize)
      imports = 32 + starts.bytesize
      [0, 32, imports, imports + entries.bytesize, @imports.size, @wide_addends ? 2 : 1, 0, 0].pack("V*") << starts << entries << names
    end

    class TrieNode
      attr_accessor :value, :edges, :at

      def initialize
        @value = nil  # what a name that ends here has: bytes
        @edges = []   # [text, node]
        @at = 0
      end
    end

    def exports_trie
      @exported = @globals.values.select { |s| s.kind >= 2 && !s.hidden && (s.piece.nil? || !home(s).out.nil? || s.piece.equal?(@start)) }.sort_by(&:name)
      all = @passed.empty? ? @exported : (@exported + @passed).sort_by(&:name)
      return "".b if all.empty?
      nodes = []
      trie(all, 0, all.size, 0, nodes)
      loop do # (a node's size depends on where the others are)
        at = 0
        moved = false
        nodes.each do |node|
          moved = true if node.at != at
          node.at = at
          at += trie_node(node).bytesize
        end
        break unless moved
      end
      nodes.map { |node| trie_node(node) }.join
    end

    # The node of the names list[low...high], which have their first `depth` bytes in common
    def trie(list, low, high, depth, nodes)
      node = TrieNode.new
      nodes << node
      if list[low].name.bytesize == depth
        s = list[low]
        node.value = "".b
        if s.reexported
          Nfld.put_uleb(node.value, 8)
          Nfld.put_uleb(node.value, s.dylib.ordinal)
          node.value << (s.original || "").b << "\0"
        else
          Nfld.put_uleb(node.value, (s.kind == 3 ? 4 : 0) | (s.piece.nil? ? 2 : s.tlv ? 1 : 0))
          Nfld.put_uleb(node.value, s.piece.nil? ? s.value : address(s) - @base)
        end
        low += 1
      end
      while low < high
        byte = list[low].name.getbyte(depth)
        stop = low + 1
        stop += 1 while stop < high && list[stop].name.getbyte(depth) == byte
        first = list[low].name
        last = list[stop - 1].name
        n = depth + 1
        n += 1 while n < first.bytesize && n < last.bytesize && first.getbyte(n) == last.getbyte(n)
        node.edges << [first.byteslice(depth, n - depth), trie(list, low, stop, n, nodes)]
        low = stop
      end
      node
    end

    def trie_node(node)
      out = "".b
      if node.value.nil? then out << "\0"
      else
        Nfld.put_uleb(out, node.value.bytesize)
        out << node.value
      end
      out << [node.edges.size].pack("C")
      node.edges.each do |text, child|
        out << text.b << "\0"
        Nfld.put_uleb(out, child.at)
      end
      out
    end

    def function_starts
      out = "".b
      last = @base
      addresses = {}
      each_named { |s| addresses[address(s)] = true if !s.piece.nil? && !s.piece.out.nil? && s.piece.out.flags & 0x80000000 != 0 }
      addresses.keys.sort.each do |addr|
        Nfld.put_uleb(out, addr - last)
        last = addr
      end
      out << "\0" * (Nfld.align(out.bytesize + 1, 8) - out.bytesize)
    end

    # The files' own symbols and the global ones that have a place in the output
    def each_named(&block)
      @objects.each { |obj| obj.symbols.each { |s| yield s if !s.nil? && !@globals.key?(s.name) && placed?(s) } }
      @globals.each_value { |s| yield s if s.kind >= 2 && placed?(s) }
    end

    def placed?(s) = s.piece.nil? || !home(s).out.nil?

    # -non_global_symbols_strip_list, -non_global_symbols_no_strip_list: a name that only the output has, and not in its table
    def left_out?(name) = (!@o.local_strip.nil? && @o.local_strip.match?(name)) || (!@o.local_keep.nil? && !@o.local_keep.match?(name))

    def symbol_table
      @strtab = " \0".b
      @string_at = {}
      @rows = "".b
      @count = 0
      @objects.each { |obj| obj.debug["__debug_info"].nil? ? old_debug_map(obj) : debug_map(obj) } if @o.strip == 0
      if @o.strip < 2
        @objects.each do |obj|
          obj.symbols.each do |s|
            next if s.nil? || s.name.nil? || s.name.empty? || s.name.start_with?("l", "L") || !s.obj.equal?(obj) || @globals[s.name].equal?(s) || !s.piece&.twin.nil? || !placed?(s)
            next if left_out?(s.name)
            add_symbol(s, 0x0e, 0)
          end
        end
        @globals.each_value { |s| add_symbol(s, 0x1e, s.kind == 3 ? 0x80 : 0) if s.kind >= 2 && s.hidden && placed?(s) && !left_out?(s.name) && !s.name.start_with?("l", "L") && (!s.piece.equal?(@start)) }
      end
      @locals = @count
      @exported.each { |s| add_symbol(s, 0x0f, (s.kind == 3 ? 0x80 : 0) | (s.name == "__mh_execute_header" ? 0x10 : 0)) }
      @defined_count = @count - @locals
      undefined = @globals.values.select { |s| s.kind < 2 && (s.got >= 0 || !s.import.nil?) }.sort_by(&:name)
      undefined.each do |s|
        ordinal = @o.flat ? 0 : s.kind == 0 || s.flat ? FLAT_LOOKUP : s.dylib.ordinal
        s.index = @count
        row(add_string(s.name), 1, 0, ordinal << 8 | (s.weak_ref ? 0x40 : 0) | (s.weak_import ? 0x80 : 0), 0)
      end
      @undefined_count = undefined.size
      @strtab << "\0" * (Nfld.align(@strtab.bytesize, 8) - @strtab.bytesize)
      [@rows, @strtab]
    end

    def row(name, type, section, desc, value)
      @rows << [name, type, section, desc & 0xffff, value & 0xffffffffffffffff].pack("VCCvQ<")
      @count += 1
    end

    EMPTY = 1 # (the place of "" in the string table, which starts with a space)

    def add_string(text)
      at = @string_at[text]
      return at unless at.nil?
      at = @strtab.bytesize
      @string_at[text] = at
      @strtab << text.b << "\0"
      at
    end

    def add_symbol(s, type, desc)
      s.index = @count
      if s.piece.nil? then row(add_string(s.name), type & 0x11 | 2, 0, desc, s.value)
      else row(add_string(s.name), type, s.piece.equal?(@start) ? 1 : s.piece.out.index, desc, address(s))
      end
    end

    # What a debugger, or dsymutil, finds the debug information by, which stays in the object files: each file with its functions and
    # variables
    def debug_map(obj)
      name, dir = compiled_from(obj)
      return if name.nil?
      row(EMPTY, 0x64, 1, 0, 0)
      row(add_string(dir.end_with?("/") ? dir : "#{dir}/"), 0x64, 0, 0, 0) unless dir.empty?
      row(add_string(name), 0x64, 0, 0, 0)
      row(add_string(File.expand_path(obj.name)), 0x66, 0, 1, obj.time)
      obj.symbols.each do |s|
        next if s.nil? || s.piece.nil? || s.name.nil? || s.name.start_with?("l", "L") || !s.obj.equal?(obj) || !s.piece.obj.equal?(obj) || !placed?(s)
        out = s.piece.out
        next if out.name == "__gcc_except_tab"
        if out.flags & 0x80000000 != 0
          size = s.piece.size - s.value
          next if s.alt
          row(EMPTY, 0x2e, out.index, 0, address(s))
          row(add_string(s.name), 0x24, out.index, 0, address(s))
          row(EMPTY, 0x24, 0, 0, size)
          row(EMPTY, 0x4e, out.index, 0, address(s))
        elsif @globals[s.name].equal?(s) then row(add_string(s.name), 0x20, 0, 0, 0)
        else row(add_string(s.name), 0x26, out.index, 0, address(s))
        end
      end
      row(EMPTY, 0x64, 1, 0, 0)
    end

    # The entries that an object file of several (-r) has already, with the new addresses, without those of what is dropped
    def old_debug_map(obj)
      gone = false
      obj.each_stab do |text, type, number, desc, value|
        case type
        when 0x2e, 0x24, 0x4e, 0x26
          to = value
          if type == 0x24 && text.empty? then next if gone # (the function's size)
          else
            section = obj.sections[number - 1]
            next if number == 0 || section.nil? || section.pieces.empty?
            piece = section.piece_at(value - section.addr)
            off = piece.out.nil?
            gone = off if type != 0x26
            next if off
            to = piece.addr + value - section.addr - piece.from
            number = piece.out.index
          end
          row(text.empty? ? EMPTY : add_string(text), type, number, desc, to)
        when 0x20
          s = @globals[text]
          row(add_string(text), type, 0, desc, 0) if !s.nil? && s.obj.equal?(obj) && s.kind >= 2
        else row(text.empty? ? EMPTY : add_string(text), type, number, desc, value)
        end
      end
    end

    # The source file's name and directory, which the first entry of .debug_info has
    def compiled_from(obj)
      data = obj.data
      info = obj.debug["__debug_info"]
      abbrev = obj.debug["__debug_abbrev"]
      return [nil, nil] if abbrev.nil? || info.size < 12
      p = info.pos + 4
      version = data.byteslice(p, 2).unpack1("v")
      if version >= 5
        table = data.byteslice(p + 4, 4).unpack1("V")
        p += 8
      else
        table = data.byteslice(p + 2, 4).unpack1("V")
        p += 7
      end
      _, p = Nfld.uleb(data, p)
      q = abbrev.pos + table
      _, q = Nfld.uleb(data, q)
      _, q = Nfld.uleb(data, q)
      q += 1
      found = {}
      loop do
        attribute, q = Nfld.uleb(data, q)
        form, q = Nfld.uleb(data, q)
        break if attribute == 0
        if form == 0x21
          _, q = Nfld.uleb(data, q)
          next
        end
        text, p = form_text(obj, data, p, form)
        return [nil, nil] if p.nil?
        found[attribute] = text if attribute == 0x03 || attribute == 0x1b
        break if found.size == 2
      end
      return [nil, nil] if found[0x03].nil?
      found[0x03].start_with?("/") ? [File.basename(found[0x03]), File.dirname(found[0x03])] : [found[0x03], found[0x1b] || ""]
    end

    # The text that a value of this form is, if it is one, and the place after it; nil for a form that is not known
    def form_text(obj, data, p, form)
      section = ->(name, at) { obj.debug[name].nil? ? nil : obj.cstring(obj.debug[name].pos + at) }
      case form
      when 0x08
        text = obj.cstring(p)
        [text, p + text.bytesize + 1]
      when 0x0e then [section.("__debug_str", data.byteslice(p, 4).unpack1("V")), p + 4]
      when 0x1f then [section.("__debug_line_str", data.byteslice(p, 4).unpack1("V")), p + 4]
      when 0x1a, 0x25, 0x26, 0x27, 0x28
        if form == 0x1a then number, p = Nfld.uleb(data, p)
        else
          width = form - 0x24
          number = 0
          width.times { |k| number |= data.getbyte(p + k) << 8 * k }
          p += width
        end
        table = obj.debug["__debug_str_offs"]
        return [nil, p] if table.nil?
        [section.("__debug_str", data.byteslice(table.pos + 8 + 4 * number, 4).unpack1("V")), p]
      when 0x0b, 0x0c, 0x11, 0x29 then [nil, p + 1]
      when 0x05, 0x12, 0x2a then [nil, p + 2]
      when 0x06, 0x13, 0x17, 0x2c then [nil, p + 4]
      when 0x01, 0x07, 0x14 then [nil, p + 8]
      when 0x19 then [nil, p]
      when 0x0d, 0x0f, 0x1b
        _, p = Nfld.uleb(data, p)
        [nil, p]
      else [nil, nil]
      end
    end

    # The symbols of the stubs and of the GOT, for tools
    def indirect_symbols
      @by_name["__TEXT,__stubs"].reserved2 = 12 unless @stubs.empty?
      @got_piece.out.reserved1 = @stubs.size unless @got.empty?
      (@stubs + @got).map { |s| s.name.nil? || (s.kind >= 2 && s.hidden) || s.piece.equal?(@start) ? 0x80000000 : s.index }.pack("V*")
    end

    # ---- the header

    def header
      commands = load_commands
      flags = 0x200085 # (MH_NOUNDEFS, MH_DYLDLINK, MH_TWOLEVEL, MH_PIE)
      flags &= ~0x200000 unless @program
      flags &= ~0x81 if @o.flat
      flags &= ~1 if @globals.each_value.any? { |s| s.kind == 0 && s.flat && !s.import.nil? }
      flags |= 0x8000 if @exported.any? { |s| s.kind == 3 }
      flags |= 0x10000 if @imports.any? { |s, _| s.kind == 3 || (s.kind == 1 && s.weak_import) }
      flags |= 0x100000 if @o.kind == 6 && @dylibs.none? { |f| f.how == :reexport }
      flags |= 0x800000 if @sections.any? { |out| out.flags & 255 == 0x13 }
      flags |= 0x2000000 if @o.app_extension
      flags |= 0x400000 if @o.mark_dead_strippable
      raise Error, "internal: the load commands changed their size" if @segments.find { |s| s.name == "__TEXT" }.sections.any? { |out| out.pos < 32 + commands.bytesize }
      [0xfeedfacf, MachObject::MACHINE, 0, @o.kind, @commands, commands.bytesize, flags, 0].pack("V*") + commands
    end

    def padded(text) = text + "\0".b * (Nfld.align(text.bytesize, 8) - text.bytesize)

    # (called first for its size, before there are addresses)
    def load_commands
      out = "".b
      @commands = 0
      add = lambda do |cmd, body|
        body = padded(body)
        out << [cmd, 8 + body.bytesize].pack("VV") << body
        @commands += 1
      end
      @segments.each do |s|
        body = [s.name, s.addr, s.size, s.pos, s.filesize, s.most, s.prot, s.sections.size, s.flags].pack("a16Q<Q<Q<Q<VVVV")
        s.sections.each do |c|
          align = 0
          align += 1 while 1 << align < c.align
          body << [c.name, s.name, c.addr, c.size, c.zero? ? 0 : c.pos, align, 0, 0, c.flags, c.reserved1, c.reserved2, 0].pack("a16a16Q<Q<VVVVVVVV")
        end
        add.(0x19, body)
      end
      if @o.kind == 6
        name = @o.install_name || @o.out
        add.(0xd, [24, 1, @o.current, @o.compatibility].pack("VVVV") + name.b + "\0")
      end
      parts = @parts || Hash.new([0, 0])
      add.(0x80000034, parts[:fixups].pack("VV"))
      add.(0x80000033, parts[:exports].pack("VV"))
      add.(2, [parts[:symtab][0], @count || 0, *parts[:strtab]].pack("VVVV"))
      add.(0xb, [0, @locals || 0, @locals || 0, @defined_count || 0, (@locals || 0) + (@defined_count || 0), @undefined_count || 0, 0, 0, 0, 0, 0, 0,
                 parts[:indirect][0], parts[:indirect][1] / 4, 0, 0, 0, 0].pack("V*"))
      add.(0xe, [12].pack("V") + "/usr/lib/dyld\0") if @program
      if @o.uuid
        @id_at = 32 + out.bytesize + 8
        add.(0x1b, "\0".b * 16)
      end
      add.(0x32, [@o.platform, @o.min_os, @o.sdk, 0].pack("VVVV"))
      add.(0x2c, [MACH_PAGE, @segments.find { |s| s.name == "__TEXT" }.filesize - MACH_PAGE, 0, 0].pack("V4")) if @o.encrypted
      add.(0x12, [12].pack("V") + @o.umbrella.b + "\0") unless @o.umbrella.nil?
      @o.clients.each { |name| add.(0x14, [12].pack("V") + name.b + "\0") }
      add.(0x2a, [0].pack("Q<"))
      add.(0x80000028, [@program && !@parts.nil? ? address(@globals[@o.entry]) - @base : 0, @o.stack_size].pack("Q<Q<")) if @program
      @dylibs.each do |f|
        weak = f.how == :weak || (f.used && !f.strong)
        add.(f.how == :reexport ? 0x8000001f : f.how == :upward ? 0x80000023 : weak ? 0x80000018 : 0xc, [24, 2, f.current, f.compatibility].pack("VVVV") + f.name.b + "\0")
      end
      @o.rpaths.uniq.each { |path| add.(0x8000001c, [12].pack("V") + path.b + "\0") }
      add.(0x26, parts[:functions].pack("VV")) if @o.function_starts
      add.(0x29, parts[:data].pack("VV"))
      add.(0x1d, (@signature || [0, 0]).pack("VV")) if @o.sign
      out
    end

    # ---- the ad-hoc signature: a hash of each 4096 bytes of the file

    def page_hash(i) = Digest::SHA256.digest(@out.byteslice(4096 * i, 4096))

    def signature_size(limit) = Nfld.align(20 + 88 + identifier.bytesize + 1 + 32 * ((limit + 4095) / 4096), 16)

    def identifier = File.basename(@o.out).b

    def signature
      limit = @signature[0]
      slots = (limit + 4095) / 4096
      hashes = 88 + identifier.bytesize + 1
      length = hashes + 32 * slots
      text = @segments.find { |s| s.name == "__TEXT" }
      out = [0xfade0cc0, 20 + length, 1, 0, 20].pack("N*")
      out << [0xfade0c02, length, 0x20400, 0x20002, hashes, 88, 0, slots, limit, 32, 2, 0, 12, 0, 0, 0, 0, 0, text.pos, text.filesize, @program ? 1 : 0]
             .pack("N9C4N4Q>Q>Q>Q>")
      out << identifier << "\0"
      @pages.each { |hash| out << hash }
      out << "\0".b * (@signature[1] - out.bytesize)
    end

    def write_map
      text = "# Path: #{@o.out}\n# Arch: arm64\n# Sections:\n# Address\tSize    \tSegment\tSection\n".dup
      @sections.each { |out| text << format("0x%08X\t0x%08X\t%s\t%s\n", out.addr, out.size, out.segment, out.name) }
      text << "# Symbols:\n# Address\tFile  Name\n"
      rows = []
      each_named { |s| rows << [address(s), s] unless s.piece.nil? }
      rows.sort_by(&:first).each { |addr, s| text << format("0x%08X\t%s\t%s\n", addr, s.obj.nil? ? "<nfld>" : s.obj.name, s.name) }
      File.binwrite(@o.map, text)
    end
  end
end
