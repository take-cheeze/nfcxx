#!/usr/bin/env ruby
# Path B link-time optimization, the link step (docs/notes/pathb-lto.md).
#   scripts/pathb-lto.rb --dir=TMP [--] LINK-COMMAND...
#   scripts/pathb-lto.rb --run [--] LINK-COMMAND...     runs that command itself, for a link without a driver of nfcxx's (MinGW's)
# LINK-COMMAND is the link as the driver would run it (cc OBJECTS LIBRARIES OPTIONS -o OUT). Standard output: the command to
# run instead, one argument per line. In it
#   - the objects that carry their unit's IR (section .nfcxx.lto, written by scripts/pathb-cc.rb --lto) and were compiled with
#     the same code options are merged (scripts/pathb-lto-merge.rb) and compiled again as one module (scripts/pathb-cc.rb
#     --lto-ir): the first of them is replaced by the new object (TMP/ltoN.o) and the others are gone;
#   - the members of an archive that this link takes and that carry IR join that module, and the archive is replaced by a copy
#     without them (TMP/aN/NAME.a). Which members the link takes is the linker's own answer: the command is run once with a
#     link map and --trace, into TMP;
#   - for a program (no -shared, -r, -rdynamic or an option of the linker this script does not know), a definition of the
#     merged module that no other file of the link names, defined or undefined, becomes internal. The other files are the
#     ones the trace names: objects, archives, shared libraries, the C library and the start files.
# Everything else is printed as given. When the merge refuses, or the merged module does not compile, the command is the one
# given and a message on standard error says why: the objects are complete objects.
# Exit status: 0; 1 when a slim object's IR did not compile (it has no code, so there is no link to fall back to); 2 for a
# usage error. NFCXX_LTO_VERBOSE=1: what was merged, left and made internal, on standard error.
# NFCXX_LTO_INTERNALIZE=0: no definition is made internal. NFCXX_LTO_KEEP=DIR: the merged IR and assembly are kept there.
require "rbconfig"
require "open3"
require "zlib"
require "stringio"
require "fileutils"
require "etc"
require "tmpdir"
require "digest"
require_relative "pathb-nothrow"
require_relative "nfcxx-mrbbc"

module PathbLto
  module_function

  ROOT = File.expand_path("..", __dir__)
  SECTION = ".nfcxx.lto"
  MAGIC_RE = /\Anfcxx-lto (1s?) /
  # options that take the next argument, which is then not an input file
  WITH_ARG = %w[-o -L -l -T -u -e -z -x -B -I -isystem -include -Xlinker -MF -MT -MQ --param -aux-info -m].freeze
  # link options under which a definition nothing else names can be made internal: they do not name symbols, or only to say
  # which ones the output exports (EXPORT_WL, -shared, -rdynamic), which the dynamic symbols of the trial link show
  # (exported_symbols). Any other option turns that step off.
  EXPORT_WL = /\A(?:-E|--(?:no-)?export-dynamic|--export-dynamic-symbol(?:-list)?(?:=.*)?|--version-script(?:=.*)?|--dynamic-list(?:=.*)?|--dynamic-list-data|--dynamic-list-cpp-new|--dynamic-list-cpp-typeinfo|--exclude-libs(?:=.*)?|-Bsymbolic|-Bsymbolic-functions|-soname(?:=.*)?|--soname(?:=.*)?|-h|--no-undefined|--dynamic-linker(?:=.*)?|-I|-Map(?:=.*)?)\z/
  # ... whose value may be the next word
  VALUE_WL = %w[-T --subsystem --out-implib --stack --image-base --export-dynamic-symbol --export-dynamic-symbol-list --version-script --dynamic-list --exclude-libs -soname --soname -h --dynamic-linker -I -Map -rpath -rpath-link].freeze
  PLAIN = %w[-shared -rdynamic -pthread -pie -no-pie -static -static-pie -static-libgcc -static-libstdc++ -s -w -g -pipe -m64 -nostartfiles
             -nostdlib -nodefaultlibs -mlittle-endian -msoft-float -mwindows -mconsole -municode -mthreads].freeze
  PLAIN_RE = /\A(?:-[LlOgWf]|-mabi=|-mcpu=|-mfloat-abi=|-std=|-march=|-mtune=|-D|-I)/
  PLAIN_WL = /\A(?:--gc-sections|--no-gc-sections|--as-needed|--no-as-needed|-O\d|--build-id(?:=.*)?|-rpath(?:=.*)?|-rpath-link(?:=.*)?|--enable-new-dtags|--disable-new-dtags|--start-group|--end-group|-z|relro|norelro|now|lazy|noexecstack|defs|--no-undefined|--hash-style=.*|--icf=.*|--strip-all|--strip-debug|-s|-S|--threads(?:=.*)?|--no-threads|--fatal-warnings|--no-fatal-warnings|--color-diagnostics(?:=.*)?|--sort-common|--warn-common|--(?:no-)?warn-(?:rwx-segments|mismatch|execstack)|--print-memory-usage|-T|-T(?:text|data|bss|rodata-segment|ldata-segment)\S*|--subsystem(?:[=,].*)?|--out-implib(?:=.*)?|--stack(?:=.*)?|--image-base(?:=.*)?|--(?:enable|disable)-(?:auto-import|runtime-pseudo-reloc)|--export-all-symbols|--exclude-all-symbols|--dynamicbase|--nxcompat|--high-entropy-va|-Bstatic|-Bdynamic|--push-state|--pop-state|-(?:static|dy|dn))\z/

  # The bytes of section NAME of the little-endian ELF file whose content is DATA (ELF64, or ELF32 for the i386 target), or nil
  def elf_section(data, name)
    return nil unless data && data.bytesize >= 52 && data.start_with?("\x7fELF".b) && data.getbyte(5) == 1
    if data.getbyte(4) == 2
      return nil if data.bytesize < 64
      shoff = data[40, 8].unpack1("Q<")
      shentsize, shnum, shstrndx = data[58, 6].unpack("S<S<S<")
      want = 64
      entry = ->(i) { data[shoff + 64 * i, 64].unpack("L<L<Q<Q<Q<Q<").values_at(0, 4, 5) }   # name, offset, size
    elsif data.getbyte(4) == 1
      shoff = data[32, 4].unpack1("L<")
      shentsize, shnum, shstrndx = data[46, 6].unpack("S<S<S<")
      want = 40
      entry = ->(i) { data[shoff + 40 * i, 40].unpack("L<L<L<L<L<L<").values_at(0, 4, 5) }
    else
      return nil
    end
    return nil if shoff == 0 || shentsize != want || shnum == 0 || shstrndx >= shnum || shoff + want * shnum > data.bytesize
    _, stroff, strsize = entry.(shstrndx)
    names = data[stroff, strsize].to_s
    shnum.times do |i|
      nameoff, off, size = entry.(i)
      return data[off, size] if names[nameoff, name.bytesize + 1] == "#{name}\0"
    end
    nil
  end

  # Windows x64 (MinGW-w64): the first bytes of a COFF object, the prefix of its tools, the option of the units
  COFF = "\x64\x86".b
  MINGW = "x86_64-w64-mingw32-"
  MINGW_FLAG = "--target=mingw64"

  # The bytes of section NAME of the x86-64 COFF object whose content is DATA, or nil. A name of more than 8 bytes is in the
  # string table, which follows the symbols (18 bytes each).
  def coff_section(data, name)
    return nil unless data && data.bytesize >= 20 && data.start_with?(COFF)
    count, _time, symbols, nsyms, optional = data[2, 16].unpack("S<L<L<L<S<")
    strings = symbols + 18 * nsyms
    count.times do |i|
      h = data[20 + optional + 40 * i, 40]
      return nil if h.nil? || h.bytesize < 40
      n = h[0, 8].sub(/\0+\z/n, "")
      if n =~ %r{\A/(\d+)\z}
        at = strings + Regexp.last_match(1).to_i
        n = data[at, name.bytesize + 1] == "#{name}\0".b ? name : ""
      end
      size, off = h[16, 8].unpack("L<L<")
      return data[off, size] if n == name
    end
    nil
  end

  # macOS arm64: the first bytes of a Mach-O file, and the sections of its segment __LLVM that hold the IR and the helpers
  MACHO = "\xcf\xfa\xed\xfe".b
  MACHO_SECTIONS = { SECTION => "__nfcxx_lto", "#{SECTION}.vh" => "__nfcxx_lto_vh" }.freeze

  # The bytes of section NAME (as the ELF object has it) of the 64-bit Mach-O object whose content is DATA, or nil
  def macho_section(data, name)
    return nil unless data && data.bytesize >= 32 && data.start_with?(MACHO) && data[12, 4].unpack1("L<") == 1   # MH_OBJECT
    want = MACHO_SECTIONS.fetch(name)
    at = 32
    data[16, 4].unpack1("L<").times do
      return nil if at + 8 > data.bytesize
      kind, size = data[at, 8].unpack("L<L<")
      return nil if size < 8
      if kind == 0x19   # LC_SEGMENT_64: its header of 72 bytes, then 80 for each section
        data[at + 64, 4].unpack1("L<").times do |i|
          h = data[at + 72 + 80 * i, 80]
          return nil if h.nil? || h.bytesize < 80
          section, segment, _addr, bytes, off = h.unpack("a16a16Q<Q<L<")
          return data[off, bytes] if section.delete("\0") == want && segment.delete("\0") == "__LLVM"
        end
      end
      at += size
    end
    nil
  end
  # The units stored in an object's bytes: [[options line, IR text, slim, vector helpers or nil], ...], empty for any other
  # file. An object that ld -r joined from several has one gzip member per unit, one after the other. slim: the object has no
  # code for the unit (-fno-fat-lto-objects, KIND 1s), so the link must compile it. The helpers are the unit's GNU vector
  # helpers, an object's bytes (section .nfcxx.lto.vh): weak hidden functions that the IR calls, which the link needs next to
  # the unit's code. Joined objects with helpers are not taken apart (the helper objects run together): no units.
  def stored_units(data)
    head = data.to_s
    section = if head.start_with?(COFF) then :coff_section
              elsif head.start_with?(MACHO) then :macho_section
              else :elf_section
              end
    raw = send(section, data, SECTION)
    return [] if raw.nil? || raw.empty?
    helpers = send(section, data, "#{SECTION}.vh")
    units = []
    io = StringIO.new(raw)
    until io.eof?
      gz = Zlib::GzipReader.new(io)
      text = gz.read
      rest = gz.unused
      gz.finish
      io.pos -= rest.bytesize if rest
      io.pos += 1 while raw.getbyte(io.pos) == 0   # (a COFF section is padded to a multiple of 4 bytes)
      line, ir = text.split("\n", 2)
      kind = line[MAGIC_RE, 1]
      return [] unless kind
      units << [line.sub(MAGIC_RE, ""), ir.to_s, kind == "1s", nil]
    end
    return [] if units.size > 1 && helpers
    units[0][3] = helpers if units.size == 1
    units
  rescue Zlib::Error
    []
  end

  # The members of the archive PATH: [[name, offset, size], ...], or nil for another file. A thin archive's members are
  # files of their own: offset is nil and name is the file's path as the archive has it (relative to the archive's directory).
  def ar_members(path)
    File.open(path, "rb") do |f|
      magic = f.read(8)
      thin = magic == "!<thin>\n"
      return nil unless thin || magic == "!<arch>\n"
      long = ""
      out = []
      loop do
        h = f.read(60)
        break if h.nil? || h.bytesize < 60
        name = h[0, 16].rstrip
        size = h[48, 10].to_i
        off = f.pos
        inline = true
        if name =~ %r{\A#1/(\d+)\z}   # BSD (Apple's ar): the name is the first bytes of the member
          n = Regexp.last_match(1).to_i
          name = f.read(n).to_s.sub(/\0+\z/n, "")
          out << [name.force_encoding("UTF-8"), off + n, size - n] unless name.start_with?("__.SYMDEF")
        elsif name.start_with?("__.SYMDEF") then nil
        elsif name == "//"
          long = f.read(size).to_s
        elsif name != "/" && name != "/SYM64/"
          name = name =~ %r{\A/(\d+)\z} ? long[Regexp.last_match(1).to_i..].to_s.split("/\n", 2)[0].to_s : name.chomp("/")
          out << [name, thin ? nil : off, size]
          inline = !thin
        end
        f.seek(off + size + (size & 1)) if inline
      end
      out
    end
  rescue SystemCallError
    nil
  end

  # The bytes of member ENTRY (of ar_members) of archive AR
  def ar_read(ar, entry)
    name, off, size = entry
    return File.binread(File.expand_path(name, File.dirname(ar))) unless off
    File.binread(ar, size, off)
  rescue SystemCallError
    nil
  end

  def note(message)
    warn("nfcxx: -flto: #{message}") if ENV["NFCXX_LTO_VERBOSE"] == "1"
  end

  def real(path)
    File.realpath(path)
  rescue SystemCallError
    File.expand_path(path)
  end

  # The indices of CMD's arguments that are input files (not options, not the argument of one)
  def input_indices(cmd)
    with_arg = @apple ? WITH_ARG + APPLE_ARG : WITH_ARG
    out = []
    skip = true   # the program
    cmd.each_with_index do |a, i|
      if skip then skip = false
      elsif with_arg.include?(a) then skip = true
      elsif !a.start_with?("-") && File.file?(a) then out << i
      end
    end
    out
  end

  # The binutils of the link: the host's, or those next to a cross compiler (x86_64-w64-mingw32-g++, csky-elf-g++)
  def tool(name)
    "#{@prefix}#{name}"
  end

  def cross_prefix(cmd)
    return MINGW if mingw?(cmd)
    csky?(cmd) || rv32?(cmd) ? cmd[0][/\A(.*-)[^-\/]+\z/, 1] : ""
  end

  # A link for bare-metal 32-bit RISC-V (scripts/nfcxx-rv32.rb): by its toolchain's compiler driver
  def rv32?(cmd)
    File.basename(cmd[0]).match?(/\Ariscv(?:32|64)?-[\w-]*(?:g\+\+|gcc)\z/)
  end

  # A link for bare-metal C-SKY (docs/notes/pathb-csky.md): by its toolchain's compiler driver or linker
  def csky?(cmd)
    File.basename(cmd[0]).match?(/\Acsky[\w-]*-(?:g\+\+|gcc|c\+\+|ld)\z/)
  end

  # The linker scripts of the command (-T FILE, as one word or two, or behind -Wl,)
  def linker_scripts(cmd)
    words = cmd.flat_map { |a| a.start_with?("-Wl,") ? a.split(",").drop(1) : [a] }
    words.each_with_index.filter_map do |a, i|
      if a == "-T" then words[i + 1]
      elsif a.start_with?("-T") && !a.match?(/\A-T(?:text|data|bss|rodata-segment|ldata-segment)/) then a.delete_prefix("-T")
      end
    end
  end

  # Every word of the linker scripts that can be a symbol (ENTRY, KEEP, PROVIDE, an expression): {name => true}, or nil when
  # one cannot be read here, or takes another file in
  def script_names(cmd)
    names = {}
    linker_scripts(cmd).each do |f|
      text = f && File.file?(f) ? File.read(f).scrub : nil
      return nil if text.nil? || text.match?(/\bINCLUDE\b/)
      text.scan(/[A-Za-z_.$][\w.$]*/) { |n| names[n] = true }
    end
    names
  end

  # A link for Windows: by MinGW-w64's compiler driver or linker
  def mingw?(cmd)
    File.basename(cmd[0]).start_with?(MINGW)
  end

  def raw_linker?(cmd)
    File.basename(cmd[0]) =~ /\A(?:.*-)?ld(?:\.\w+)?\z/ ? true : false
  end

  # macOS: a link by the host's compiler driver or linker (ld64 and its successor). What differs from ELF is in the note.
  # Options of the driver and of ld that take the next word ...
  APPLE_ARG = %w[-U -arch -target -isysroot -syslibroot -framework -weak_framework -F -iframework -install_name -current_version
                 -compatibility_version -rpath -undefined -exported_symbols_list -unexported_symbols_list -exported_symbol
                 -unexported_symbol -force_load -macos_version_min -macosx_version_min -map -dylib_install_name
                 -dylib_current_version -dylib_compatibility_version -object_path_lto].freeze
  # ... and the ones without a value. Neither names a symbol, but for what the output exports (exported_symbols).
  APPLE_PLAIN = %w[-dynamiclib -dylib -bundle -dynamic -execute -export_dynamic -dead_strip -dead_strip_dylibs -ObjC -all_load -demangle -no_pie
                   -x -S -headerpad_max_install_names -no_compact_unwind -no_warn_duplicate_libraries -no_deduplicate
                   -no_fixup_chains -fixup_chains -no_uuid -reproducible -ld_classic -ld_new -search_paths_first
                   -no_exported_symbols].freeze
  APPLE_EXPORTS = %w[-export_dynamic -rdynamic -exported_symbols_list -exported_symbol -unexported_symbols_list -unexported_symbol].freeze

  def apple?(cmd)
    RUBY_PLATFORM.include?("darwin") && !mingw?(cmd) && !csky?(cmd)
  end

  # The command's words with the ones behind -Wl, and -Xlinker as words of their own
  def linker_words(cmd)
    cmd.drop(1).reject { |a| a == "-Xlinker" }.flat_map { |a| a.start_with?("-Wl,") ? a.split(",").drop(1) : [a] }
  end

  def apple_export_reason(cmd)
    skip = false
    linker_words(cmd).each do |a|
      if skip then skip = false
      elsif APPLE_ARG.include?(a) || %w[-o -L -l].include?(a) then skip = true
      elsif a == "-platform_version" then return "the link option #{a}"   # (three values: a command of ld's own)
      elsif !a.start_with?("-") || APPLE_PLAIN.include?(a) || PLAIN.include?(a) || a =~ PLAIN_RE then nil
      elsif a.match?(/\A(?:-mmacosx-version-min=|-mmacos-version-min=|--target=|--sysroot=|-F|-stdlib=|-weak-l|-weak_library|-hidden-l|-headerpad|-O\d)/) then nil
      else return "the link option #{a}"
      end
    end
    nil
  end

  # Why no definition may be made internal for this command, or nil
  def export_reason(cmd)
    return "NFCXX_LTO_INTERNALIZE=0" if ENV["NFCXX_LTO_INTERNALIZE"] == "0"
    return "a .def file" if mingw?(cmd) && cmd.any? { |a| a.end_with?(".def") }   # (an export can name another symbol)
    return apple_export_reason(cmd) if @apple
    raw = raw_linker?(cmd)   # ld itself: its options are not behind -Wl,
    value = false            # the next linker word is the value of the one before (-Wl,-soname,x.so or -Wl,-soname -Wl,x.so)
    linker_word = lambda do |w|
      if value
        value = false
        next true
      end
      value = VALUE_WL.include?(w)
      w.match?(PLAIN_WL) || w.match?(EXPORT_WL)
    end
    skip = true
    cmd.each do |a|
      if skip then skip = false
      elsif raw && value then value = false
      elsif a == "-T" then skip = true   # a linker script: what it names stays external (script_names)
      elsif a.match?(/\A-T./) then nil
      elsif a == "-o" || a == "-L" || a == "-l" || a == "-z" || (raw && a == "-m") then skip = true
      elsif raw && a.start_with?("-") && (a =~ /\A-[Ll]./ || a == "-nostdlib" || linker_word.(a)) then nil
      elsif !a.start_with?("-") || PLAIN.include?(a) then nil
      elsif a.start_with?("-Wl,")
        return "the link option #{a}" unless a.split(",").drop(1).all?(&linker_word)
      elsif a =~ PLAIN_RE then nil
      else return "the link option #{a}"
      end
    end
    nil
  end

  # After a trial link that failed: whether the link itself is what fails, so that compiling the module for it would only
  # delay the linker's report. An input file is missing; or the objects do not link as they are (not asked of a slim unit:
  # its stub refers to all that its IR names, also from code that the compile drops).
  def link_fails?(cmd, dir, groups)
    skip = true   # the program
    cmd.each do |a|
      if skip then skip = false
      elsif WITH_ARG.include?(a) then skip = true
      elsif !a.start_with?("-") && a =~ /\.(?:o|a|so)\z/ && !File.exist?(a) then return true
      end
    end
    return false if groups.values.flatten.any?(&:slim)
    probe = cmd.dup
    out_at = probe.index("-o")
    if out_at then probe[out_at + 1] = File.join(dir, "trace.out")
    else probe.push("-o", File.join(dir, "trace.out"))
    end
    _text, st = Open3.capture2e(*probe)
    !st.success?
  rescue SystemCallError
    false
  end

  # The names the output of the trial link (trace_link) exports: its dynamic symbols, defined or not. A shared library's
  # interface, less what a version script makes local; for a program, what -rdynamic or a dynamic list adds and what a
  # library of the link refers to. nil when nm fails.
  def exported_symbols(file)
    return exported_by_dll(file) if File.binread(file, 2) == "MZ"
    return exported_by_macho(file) if @apple
    text, st = Open3.capture2(tool("nm"), "-D", "-P", file, err: File::NULL)
    return nil unless st.success?
    text.each_line.to_h { |l| [l[/\A\S+/].to_s.sub(/@.*\z/, ""), true] }
  rescue SystemCallError
    nil
  end

  # ... of a Windows program or DLL: the names in its export table
  def exported_by_dll(file)
    text, st = Open3.capture2("#{MINGW}objdump", "-p", file, err: File::NULL)
    return nil unless st.success?
    names = {}
    table = text[/^\[Ordinal\/Name Pointer\] Table.*?\n(.*?)(?:\n\n|\z)/m, 1].to_s
    table.scan(/^\s*\[\s*\d+\].*?(\S+)$/) { |(n)| add_name(names, n) }
    names
  end

  # ... of a Mach-O file. An ordinary program exports every global name it has, wanted or not, so there its list says nothing:
  # as with Apple's own link-time optimization, only -rdynamic (ld's -export_dynamic) or an export list keeps them. What a
  # library of the link could take from the program (operator new, an inline function) is a name of that library, which
  # named_symbols has.
  def exported_by_macho(file)
    return {} unless @exports
    text, st = Open3.capture2("nm", "-gU", "-P", file, err: File::NULL)
    return nil unless st.success?
    names = {}
    text.each_line { |l| add_apple_name(names, l[/\A\S+/].to_s) }
    names
  end

  # A Mach-O symbol is the name of the IR with an underscore in front
  def add_apple_name(names, n)
    names[n.delete_prefix("_")] = true unless n.empty?
  end
  # Emulated thread-local storage (Windows): the symbol of the variable X is __emutls_v.X
  def add_name(names, n)
    names[n] = true
    names[n.delete_prefix("__emutls_v.")] = true if n.start_with?("__emutls_v.")
  end

  # Run the link once into DIR with a map and --trace. Returns [files the linker read, {archive => [member, ...]}, {path of a
  # file taken as an archive member => true}], or nil when that link fails (the real link then reports why).
  def trace_link(cmd, dir)
    return trace_macho(cmd, dir) if @apple
    map = File.join(dir, "trace.map")
    out_at = cmd.index("-o")
    probe = cmd.dup
    if out_at then probe[out_at + 1] = File.join(dir, "trace.out")
    else probe.push("-o", File.join(dir, "trace.out"))
    end
    # (--defsym: the symbol that keeps a slim object from being linked as it is, scripts/pathb-lto-stub.rb)
    # A command that is the linker itself (ld -m elf_i386 ..., the 32-bit x86 target's free-standing links) takes the options
    # as they are; a compiler driver passes them on.
    opts = ["--trace", "-Map=#{map}", "--defsym=__nfcxx_slim_object_link_with_flto=0"]
    # (the device code's symbol, scripts/pathb-lto-cuda.rb: while that step looks for its units, nothing defines it)
    # The command's compiler can be scripts/gcc-cc.rb, which has that step too: not in this link.
    device = File.basename(dir) == "cu-trace"
    opts << "--defsym=__nfcxx_cuda_link_with_flto=0" if device
    opts = opts.map { |o| "-Wl,#{o}" } unless raw_linker?(cmd)
    text, st = Open3.capture2e(device ? { "NFCXX_LTO_DEVICE" => "0" } : {}, *probe, *opts)
    return nil unless st.success? && File.file?(map)
    files = {}
    text.each_line do |l|
      l = l.chomp
      l = Regexp.last_match(1) if l =~ /\A\((.+?)\)\S+\z/ || l =~ /\A(.+\.a)\(.+\)\z/
      files[real(l)] = true if File.file?(l)
    end
    taken = {}
    File.binread(map).scan(/(\S+\.a)\(([^()\s]+)\)/) do |ar, member|
      next unless File.file?(ar)
      (taken[real(ar)] ||= {})[member] = true
    end
    # a thin archive's member is listed by its own path, in the first section of the map
    included = {}
    File.binread(map)[/^Archive member included.*?\n\n(.*?)\n\n/m, 1].to_s.each_line do |l|
      path = l[/\A\S+/]
      included[real(path)] = true if path && File.file?(path)
    end
    [files.keys, taken.transform_values(&:keys), included]
  rescue SystemCallError
    nil
  end

  # ... on macOS. The map has every file the link used, libraries and archive members ("libx.a(m.o)", or "libx.a[2](m.o)" in
  # older linkers). (-t would name every member of an archive, taken or not.) -U: the symbol of a slim object may be undefined.
  def trace_macho(cmd, dir)
    map = File.join(dir, "trace.map")
    probe = cmd.dup
    if (at = cmd.index("-o")) then probe[at + 1] = File.join(dir, "trace.out")
    else probe.push("-o", File.join(dir, "trace.out"))
    end
    opts = ["-map", map, "-U", "___nfcxx_slim_object_link_with_flto"]
    opts = opts.map { |o| ["-Xlinker", o] }.flatten unless raw_linker?(cmd)
    _text, st = Open3.capture2e(*probe, *opts)
    return nil unless st.success? && File.file?(map)
    files = {}
    taken = {}
    File.binread(map)[/^# Object files:\n(.*?)^# Sections:/m, 1].to_s.each_line do |l|
      path = l.chomp[/\A\[\s*\d+\] (.+)\z/, 1]
      next unless path
      path = path.dup.force_encoding("UTF-8")
      if File.file?(path) then files[real(path)] = true
      elsif path =~ /\A(.+?)(?:\[\d+\])?\(([^()]+)\)\z/ && File.file?(Regexp.last_match(1))
        ar, member = Regexp.last_match(1), Regexp.last_match(2)
        files[real(ar)] = true
        (taken[real(ar)] ||= {})[member] = true
      end
    end
    input_indices(cmd).each { |i| files[real(cmd[i])] = true }
    [files.keys, taken.transform_values(&:keys), {}]
  rescue SystemCallError
    nil
  end
  # The symbols the files name (defined or undefined, external): {name => true}, or nil when nm fails on one of them.
  # SKIP: {archive => {member => true}}, the members that are part of the merged module.
  def named_symbols(files, skip)
    return named_by_macho(files, skip) if @apple
    names = {}
    files.each do |f|
      head = File.binread(f, 8).to_s
      dynamic = head.start_with?("\x7fELF".b) && File.binread(f, 2, 16).to_s.unpack1("S<") == 3
      coff = head.start_with?(COFF)
      next unless dynamic || coff || head.start_with?("\x7fELF".b) || head == "!<arch>\n"   # a linker script names files the trace lists
      text, st = Open3.capture2(tool("nm"), dynamic ? "-D" : "-g", "-P", f, err: File::NULL)
      return nil unless st.success? || !text.empty?
      skipped = skip[f] || {}
      on = true
      text.each_line do |l|
        if l =~ /\A.*\[(.+)\]:\s*\z/ then on = !skipped[Regexp.last_match(1)]
        elsif on
          n = l[/\A\S+/].to_s
          add_name(names, n.sub(/@.*\z/, "")) unless n.empty?
        end
      end
    end
    names
  rescue SystemCallError
    nil
  end

  # ... on macOS: of objects, archives, libraries and the SDK's text files that stand for its libraries (.tbd)
  def named_by_macho(files, skip)
    names = {}
    files.each do |f|
      head = File.binread(f, 64).to_s
      next unless head.start_with?(MACHO, "\xca\xfe\xba\xbe".b, "!<arch>\n", "--- !tapi", "{")
      text, st = Open3.capture2("nm", "-g", "-P", f, err: File::NULL)
      return nil unless st.success? || !text.empty?
      skipped = skip[f] || {}
      on = true
      text.each_line do |l|
        if l =~ /\A(?:.*\()?([^()]+)\)?:\s*\z/ then on = !skipped[Regexp.last_match(1)]
        elsif on then add_apple_name(names, l[/\A\S+/].to_s)
        end
      end
    end
    names
  end

  def merge_cmd(merged, irs, extra = [])
    Open3.capture2(RbConfig.ruby, File.join(ROOT, "scripts", "pathb-lto-merge.rb"), *extra, "--units=#{merged}.units", "-o", merged, *irs)
  end

  # A stored unit of the link. pos: the index in the command of the file it came from; owner: that file ([path] or
  # [archive, member]); joined: it is part of a merged module; obj: the object compiled from it alone (a slim unit that did
  # not join).
  Unit = Struct.new(:pos, :label, :ir, :member, :helpers, :slim, :owner, :path, :joined, :obj, :why)

  # FLAGS for the compile of UNITS. C-SKY: C alone gets no unwind tables, as in its own compile (they are data that a
  # program's image carries); a module with a C++ unit in it has them for all its functions.
  def c_flags(flags, units)
    list = flags.split("\x1f")
    return flags if !list.include?("--target=csky") || list.include?("--lto-c")
    units.all? { |u| u.ir[0, 4096][/\A\(ir-module "((?:[^"\\]|\\.)*)"/, 1].to_s.end_with?(".c") } ? "#{flags}\x1f--lto-c" : flags
  end

  def pathb_cc
    ENV["NFCXX_PATHB_CC"].to_s.empty? ? [RbConfig.ruby, File.join(ROOT, "scripts", "pathb-cc.rb")] : [ENV["NFCXX_PATHB_CC"]]
  end

  # The command of a part's compile: the compiled helper where it is built, which starts in a tenth of Ruby's time
  def part_cc
    exe = ENV["NFCXX_PATHB_CC"].to_s.empty? ? NfcxxMrbbc.exe("pathb-cc") : nil
    exe ? [exe] : pathb_cc
  rescue NfcxxMrbbc::Unavailable
    pathb_cc
  end

  # Compile the IR module FILE with the code options FLAGS to OBJ. Returns nil, or the first line of what went wrong.
  def compile_ir(file, flags, obj)
    keep = ENV["NFCXX_LTO_KEEP"].to_s.empty? ? [] : ["--keep=#{ENV["NFCXX_LTO_KEEP"]}"]
    _out, err, st = Open3.capture3({ "NFCXX_LTO" => "0" }, *pathb_cc, "--lto-ir=#{file}", *flags.split("\x1f"), *keep, "-o", obj)
    st.success? && File.file?(obj) ? nil : err.lines.first.to_s.chomp
  end

  # Compile the merged module FILE to OBJ in parts ("Partitions" in the note): the IR passes run on the whole module, then
  # its functions are cut into parts (scripts/pathb-lto-split.rb) that go through the SSA stage, QBE and the assembler side
  # by side, and ld -r joins their objects. An internal name that crosses a cut is global from the assembler to the join
  # (objcopy --globalize-symbols) and local again after it. Returns nil, or why the module was not compiled this way (the
  # caller then compiles it whole): one processor, NFCXX_LTO_PARTITIONS=0, options whose code is not per function (the
  # sanitizers, the profilers, the other emitter), a small module, or a part that did not compile.
  def compile_parts(file, flags, obj, prefix)
    jobs = (ENV["NFCXX_LTO_JOBS"] || Etc.nprocessors).to_i
    return "one processor" if jobs < 2
    return "NFCXX_LTO_PARTITIONS=0" if ENV["NFCXX_LTO_PARTITIONS"] == "0"
    fl = flags.split("\x1f")
    odd = fl.find { |f| %w[--asan --safe-pointers --profile].include?(f) || f.start_with?("--profile-ir", "--emitter=") }
    return "the option #{odd}" if odd
    opt = "#{prefix}.opt.ir"
    _out, err, st = Open3.capture3({ "NFCXX_LTO" => "0" }, *pathb_cc, "--lto-ir=#{file}", *fl, "--lto-emit-ir=#{opt}", "-o", obj)
    return "the IR passes: #{err.lines.first.to_s.chomp}" unless st.success? && File.file?(opt)
    why = parts_of(opt, fl, obj, prefix, jobs)
    note("the module's code was generated in #{why} parts") if why.is_a?(Integer)
    why.is_a?(Integer) ? nil : why
  end

  # The code of the module OPT (IR after the passes) to OBJ, in parts: the number of parts, or why not (a String).
  # FL: the code options. Also the back half of an ordinary compile of a large unit (scripts/pathb-cc.rb, --parts below).
  # CUT: the number of parts that the IR passes wrote already (scripts/pathb-ir-flat.rb --parts), in place of OPT.
  def parts_of(opt, fl, obj, prefix, jobs, min_total = 0, cut = 0)
    # (NFCXX_RUBY_YJIT: the parts' compiles ask whether the Ruby has YJIT, scripts/pathb-cc.rb ruby_yjit?)
    env = { "NFCXX_LTO" => "0", "NFCXX_RUBY_YJIT" => ENV["NFCXX_RUBY_YJIT"] || (defined?(RubyVM::YJIT) ? "1" : "0") }
    n = cut
    if n < 2
      # more parts than processors: the time of a part grows faster than its size, and a part waits for the others only once
      want = (ENV["NFCXX_LTO_PARTITIONS"] || [3 * jobs, 16].min).to_i
      least = ENV["NFCXX_LTO_PART_MIN"].to_s.empty? ? [] : ["--min=#{ENV["NFCXX_LTO_PART_MIN"]}"]   # (the tests cut small modules)
      least << "--min-total=#{min_total}" if min_total > 0
      out, st = Open3.capture2(RbConfig.ruby, File.join(ROOT, "scripts", "pathb-lto-split.rb"), "--parts=#{want}", *least, "--prefix=#{prefix}.p", opt)
      n = out.to_i
      return "a small module" unless st.success? && n >= 2
    end
    part = ->(k) { "#{prefix}.p#{k}" }
    if @apple && (why = own_names(n.times.map(&part), "#{prefix}.p"))
      return why
    end
    done = Array.new(n)
    cc = part_cc
    compile = lambda do |k|
      Thread.new do
        _o, e, s = Open3.capture3(env, *cc, "--lto-ir=#{part.(k)}.ir", *fl, "--ir-opt=none", "--lto-part=#{part.(k)}", "-o", "#{part.(k)}.o")
        done[k] = s.success? && File.file?("#{part.(k)}.o") ? :ok : "part #{k}: #{e.lines.first.to_s.chomp}"
      end
    end
    # NFCXX_LTO_CACHE: a part's facts (below) depend on its IR alone, its code on the answer to them as well, for the names
    # its IR has. A part whose facts are in the cache waits for the answer before it is known whether its code is too.
    texts = n.times.map { |k| cache_key("part") ? File.binread("#{part.(k)}.ir") : nil }
    facts = texts.map { |t| t && cache_key("facts", fl.join("\x1f"), t) }
    held = n.times.select { |k| cache_get(facts[k], "#{part.(k)}.facts.got") && File.rename("#{part.(k)}.facts.got", "#{part.(k)}.facts") }
    workers = (n.times.to_a - held).map { |k| compile.(k) }
    # The exception tables' nothrow analysis is the whole module's (nothrow_callees of scripts/pathb-ssa-qbe.rb): every part
    # writes what its functions call and waits; the functions from which no exception can leave are the answer to all.
    good = nil
    loop do
      if n.times.all? { |k| File.exist?("#{part.(k)}.facts") }
        good = nothrow_good(n.times.map { |k| "#{part.(k)}.facts" })
        break
      end
      break if n.times.any? { |k| done[k] && !File.exist?("#{part.(k)}.facts") }   # a part ended before its facts
      sleep 0.002
    end
    n.times do |k|
      File.write("#{part.(k)}.good.tmp", good ? good.map { |name| "#{name}\n" }.join : "")
      File.rename("#{part.(k)}.good.tmp", "#{part.(k)}.good")
    end
    good_set = (good || []).to_h { |name| [name, true] }
    objs = texts.map do |t|
      next unless t && good
      named = t.scan(/"((?:[^"\\]|\\.)*)"/).flatten.uniq.select { |name| good_set[name] }.sort
      cache_key("code", fl.join("\x1f"), t, named.join("\n"))
    end
    hits = held.select { |k| cache_get(objs[k], "#{part.(k)}.o") }
    hits.each { |k| done[k] = :ok }
    workers.concat((held - hits).map { |k| compile.(k) })
    workers.each(&:join)
    failed = done.find { |d| d != :ok }
    return failed if failed || good.nil?
    n.times do |k|
      next if hits.include?(k)
      cache_put(facts[k], "#{part.(k)}.facts")
      cache_put(objs[k], "#{part.(k)}.o")
    end
    note("#{hits.size} of #{n} parts are from the cache") if texts[0]
    join(n.times.map(&part), fl, obj, "#{prefix}.p") || n
  end

  # The objects P.o of PARTS joined to OBJ (ld -r). An internal name that crosses a cut (P.globalize) is global until then, and
  # local again after it (PREFIX.localize). Returns nil, or what failed.
  def join(parts, fl, obj, prefix)
    return join_coff(parts, obj, prefix) if fl.include?(MINGW_FLAG)
    return join_macho(parts, obj) if @apple
    # (each part's objcopy is its own file's: side by side)
    copies = parts.select { |p| File.size?("#{p}.globalize") }.map do |p|
      Process.spawn(tool("objcopy"), "--globalize-symbols=#{p}.globalize", "#{p}.o", err: File::NULL)
    end
    return "objcopy failed" unless copies.map { |pid| Process.wait2(pid)[1].success? }.all?
    emulation = fl.include?("--i386") || fl.include?("--target=linux_i686") ? ["-m", "elf_i386"] : []
    emulation << "--no-warn-mismatch" if fl.any? { |f| f.match?(/\A--csky-cpu=ck803ef?\z/) }   # (scripts/nfcxx-csky.rb)
    return "ld -r failed" unless system(tool("ld"), "-r", *emulation, "-o", obj, *parts.map { |p| "#{p}.o" }, err: File::NULL)
    return nil unless File.size?("#{prefix}.localize")
    system(tool("objcopy"), "--localize-symbols=#{prefix}.localize", obj, err: File::NULL) ? nil : "objcopy failed"
  end

  # ... for Windows: OBJ is an archive of the parts, which the link takes whole (link_words), and not one object: MinGW's
  # ld -r sorts .pdata, the unwinder's table of functions, by addresses that are still relative to each part, and it resolves
  # weak externals between the parts wrongly. So an internal X that crosses a cut stays global. It gets a name of its own
  # (X.ltoN.p, N the module's), and with it the cells that the linker keeps one of by name: .refptr.X, through which the
  # objects of other files reach their X, and __emutls_v.X, a thread-local X.
  def join_coff(parts, obj, prefix)
    names = File.size?("#{prefix}.localize") ? File.readlines("#{prefix}.localize", chomp: true) : []
    unless names.empty?
      own = ".#{File.basename(prefix)}"
      kinds = ["", "__emutls_v.", "__emutls_t."]
      File.write("#{prefix}.redefine", names.flat_map { |n| [*kinds, ".refptr.", ".refptr.__emutls_v."].map { |k| "#{k}#{n} #{k}#{n}#{own}\n" } }.join)
      parts.each do |p|
        return "objcopy failed" unless system("#{MINGW}objcopy", "--redefine-syms=#{prefix}.redefine", "#{p}.o", err: File::NULL)
        next unless File.size?("#{p}.globalize")
        File.write("#{p}.own", File.readlines("#{p}.globalize", chomp: true).flat_map { |n| kinds.map { |k| "#{k}#{n}#{own}\n" } }.join)
        return "objcopy failed" unless system("#{MINGW}objcopy", "--globalize-symbols=#{p}.own", "#{p}.o", err: File::NULL)
      end
    end
    FileUtils.rm_f(obj)
    system("#{MINGW}ar", "rcs", obj, *parts.map { |p| "#{p}.o" }, err: File::NULL) ? nil : "ar failed"
  end

  # ... for macOS: an archive of the parts too, which the link takes whole. (There is no objcopy to make a name local again
  # after ld -r.) The internal names that cross a cut have names of their own by now (own_names).
  def join_macho(parts, obj)
    FileUtils.rm_f(obj)
    system("ar", "rcs", obj, *parts.map { |p| "#{p}.o" }, out: File::NULL, err: File::NULL) ? nil : "ar failed"
  end

  # macOS: an internal name that crosses a cut of the module (PREFIX.localize) becomes X.ltoN.p in the IR of all PARTS, N the
  # module's, for it stays a symbol of the link: hidden (P.ir.hidden, which scripts/pathb-cc.rb reads), but another file may
  # have an X. Returns nil, or why it cannot be renamed.
  def own_names(parts, prefix)
    names = File.size?("#{prefix}.localize") ? File.readlines("#{prefix}.localize", chomp: true) : []
    return nil if names.empty?
    own = names.to_h { |n| ["\"#{n}\"".b, "\"#{n}.#{File.basename(prefix)}\"".b] }
    bare = names.to_h { |n| ["\"#{n.delete_prefix("__nfcxx_ldr_")}\"".b, true] }
    parts.each do |p|
      text = File.binread("#{p}.ir")
      return "a long double thunk of an internal name" if text.scan(/^\(x87-thunk \w+ ("(?:[^"\\]|\\.)*")/n).any? { |(n)| bare[n] }
      text.gsub!(/^\(alias [^\n]*/n) { |l| l.gsub(/"(?:[^"\\]|\\.)*"/n) { |n| own[n] || n } }
      text.gsub!(/([&@]|^\((?:function|global|data) )("(?:[^"\\]|\\.)*")/n) { "#{$1}#{own[$2] || $2}" }
      File.binwrite("#{p}.ir", text)
      File.write("#{p}.ir.hidden", own.values.map { |n| "#{n[1...-1]}\n" }.join)
    end
    nil
  end

  # The words of the link command for the compiled module OBJ
  def link_words(cmd, obj)
    return [obj] unless File.binread(obj, 8) == "!<arch>\n"
    if @apple
      all = ["-force_load", obj]
      return raw_linker?(cmd) ? all : all.flat_map { |a| ["-Xlinker", a] }
    end
    all = ["--whole-archive", obj, "--no-whole-archive"]
    raw_linker?(cmd) ? all : ["-Wl,#{all[0]}", obj, "-Wl,#{all[2]}"]
  end

  # The functions of a module in parts that let no exception out: the fixed point of nothrow_callees over the parts' facts
  # (name, risky, callees: nothrow_facts of scripts/pathb-ssa-qbe.rb)
  def nothrow_good(files)
    defs = {}
    files.each do |f|
      File.foreach(f, chomp: true) do |l|
        name, risky, *callees = l.split("\t")
        defs[name] ||= [risky == "1", callees]
      end
    end
    callers = Hash.new { |h, k| h[k] = [] }
    bad = {}
    work = []
    defs.each do |name, (risky, callees)|
      callees.each do |c|
        if defs.key?(c) then callers[c] << name
        elsif !PathbNothrow.extern?(c) then risky = true
        end
      end
      next unless risky
      bad[name] = true
      work << name
    end
    until work.empty?
      callers[work.pop].each do |name|
        next if bad[name]
        bad[name] = true
        work << name
      end
    end
    defs.keys.reject { |name| bad[name] }
  end

  # A stamp of the tools that turn IR into an object, for the keys of the thin mode's cache
  def tool_stamp
    files = Dir[File.join(ROOT, "scripts", "pathb-*")] + Dir[File.join(ROOT, "build", "mrbbc-scripts", "*")] +
            [File.join(ROOT, "build", "qbe", "qbe"), File.join(ROOT, "build", "pathb-cg", "pathb-cg")]
    # (and the settings that change what a compile writes: the inliner's and the passes')
    env = ENV.select { |k, _| k.start_with?("NFCXX_", "PATHB_") && !k.start_with?("NFCXX_LTO") && !k.end_with?("_JOBS", "_MRBBC_MAX", "_RUBY_YJIT") }
    env = env.sort.map { |k, v| "#{k}=#{v}" }
    Digest::SHA256.hexdigest((files.sort.map { |f| File.file?(f) ? "#{f} #{File.size(f)} #{File.mtime(f).to_f}" : f } + env).join("\n"))
  end

  # NFCXX_LTO_CACHE=DIR: what a link compiled, under the hash of all it was made from (tool_stamp among it). Nothing here
  # removes old entries; the directory can be deleted at any time.
  def cache_key(kind, *from)
    dir = ENV["NFCXX_LTO_CACHE"].to_s
    return nil if dir.empty?
    @stamp ||= tool_stamp
    File.join(dir, Digest::SHA256.hexdigest([kind, @stamp, *from.map { |x| "#{x.bytesize}:#{x}" }].join("\0")))
  end

  # The entry KEY to FILE; false when there is none
  def cache_get(key, file)
    return false unless key && File.file?(key)
    FileUtils.cp(key, file)
    true
  rescue SystemCallError   # (deleted meanwhile)
    false
  end

  def cache_put(key, file)
    return unless key
    FileUtils.mkdir_p(File.dirname(key))
    tmp = "#{key}.#{Process.pid}.#{Thread.current.object_id}.tmp"
    FileUtils.cp(file, tmp)
    File.rename(tmp, key)
  rescue SystemCallError => e
    note("the cache could not be written (#{e.message})")
  end

  # -flto=thin (NFCXX_LTO_MODE=thin; docs/notes/pathb-lto.md, "Thin"): the units IRS are not merged. Each is compiled by
  # itself, with the small functions it calls of the other units imported for its inliner (scripts/pathb-lto-thin.rb), the
  # compiles side by side, and ld -r joins the objects into OBJ. NFCXX_LTO_CACHE=DIR keeps each unit's object under the
  # hash of its module, the code options and the tools, so a link after a change compiles only the units the change
  # reaches. Returns nil, or why not (the caller then merges the units as without thin).
  def compile_thin(irs, flags, obj, prefix, named = nil)
    fl = flags.split("\x1f")
    extra = named ? ["--internalize=#{named}"] : []
    report, st = Open3.capture2(RbConfig.ruby, File.join(ROOT, "scripts", "pathb-lto-thin.rb"), "--prefix=#{prefix}.t", *extra, *irs)
    return "the import step failed" unless st.success?
    report.each_line { |l| note(l =~ /^virtual (\d+)/ ? "#{$1} virtual calls have one known target" : "thin: #{l.chomp}") }
    if @apple && (why = own_names(irs.size.times.map { |k| "#{prefix}.t#{k}" }, "#{prefix}.t"))
      return why
    end
    cached = !cache_key("thin").nil?   # (and the stamp is made before the threads start)
    jobs = [(ENV["NFCXX_LTO_JOBS"] || Etc.nprocessors).to_i, 1].max
    n = irs.size
    done = Array.new(n)
    hits = 0
    queue = (0...n).to_a
    workers = [jobs, n].min.times.map do
      Thread.new do
        while (k = queue.shift)
          ir = "#{prefix}.t#{k}.ir"
          o = "#{prefix}.t#{k}.o"
          key = cache_key("thin", flags, File.binread(ir), File.binread("#{ir}.imported"))
          if cache_get(key, o)
            hits += 1
            done[k] = :ok
            next
          end
          _o, e, s = Open3.capture3({ "NFCXX_LTO" => "0" }, *pathb_cc, "--lto-ir=#{ir}", *fl, "-o", o)
          done[k] = s.success? && File.file?(o) ? :ok : "unit #{k}: #{e.lines.first.to_s.chomp}"
          cache_put(key, o) if done[k] == :ok
        end
      end
    end
    workers.each(&:join)
    failed = done.find { |d| d != :ok }
    return failed if failed
    why = join(n.times.map { |k| "#{prefix}.t#{k}" }, fl, obj, "#{prefix}.t")
    return why if why
    note("thin: #{n} units compiled side by side#{cached ? ", #{hits} from the cache" : ""}")
    nil
  end

  # The merged module FILE to OBJ: in parts where that applies, else whole. Returns nil, or what went wrong.
  def compile_module(file, flags, obj)
    # the whole module, when nothing of it changed (a part is cached by itself, parts_of)
    units = File.file?("#{file}.units") ? File.binread("#{file}.units") : ""
    how = "#{@whole} " + %w[NFCXX_LTO_PARTITIONS NFCXX_LTO_PART_MIN NFCXX_LTO_UNIT_BUDGETS NFCXX_LTO_JOBS].map { |v| ENV[v].to_s }.join(" ")
    key = cache_key("module", flags, how, Etc.nprocessors.to_s, units, File.binread(file))
    if cache_get(key, obj)
      note("the module's code is from the cache")
      return nil
    end
    why = @whole ? "a DLL" : compile_parts(file, flags, obj, obj.delete_suffix(".o"))
    if why
      note("the module's code is generated in one piece (#{why})")
      why = compile_ir(file, flags, obj)
    end
    cache_put(key, obj) if why.nil?
    why
  end

  # CMD with the object of the device code that this link compiles (.cu units, docs/notes/cuda-lto.md), or nil when that failed
  def with_device_code(cmd, dir)
    require_relative "pathb-lto-cuda"
    PathbLtoCuda.add(cmd, dir)
  end

  def rewrite(cmd, dir)
    FileUtils.mkdir_p(dir)
    cmd = with_device_code(cmd, dir)
    return nil unless cmd
    @mingw = mingw?(cmd)
    @prefix = cross_prefix(cmd)
    @apple = apple?(cmd)
    if @apple   # (a library's interface, or what the command says a program exports: exported_by_macho)
      @exports = (linker_words(cmd) & [*APPLE_EXPORTS, "-dynamiclib", "-dylib", "-bundle", "-shared"]).any?
    end
    ENV["CSKY_PREFIX"] = @prefix if csky?(cmd)   # (the units' compiles take the same toolchain)
    # (a DLL exports every global name unless told which, and the names that cross the cuts of a module are global there)
    @whole = @mingw && (cmd & %w[-shared -mdll --shared -Wl,--export-all-symbols]).any?
    FileUtils.mkdir_p(dir)
    inputs = input_indices(cmd)
    objects = inputs.select { |i| cmd[i].end_with?(".o") }
    archives = inputs.select { |i| cmd[i].end_with?(".a") }
    if @apple   # an archive that an option names too (-force_load FILE) stays whole: the option would still take all of it
      forced = linker_words(cmd).each_cons(2).filter_map { |a, b| real(b) if a == "-force_load" }
      archives.reject! { |i| forced.include?(real(cmd[i])) }
    end
    groups = {}   # code options => [Unit, ...]
    add = lambda do |pos, label, member, owner, stored|
      stored.each_with_index do |(flags, ir, slim, helpers), n|
        name = stored.size > 1 ? "#{label}[#{n + 1}]" : label
        (groups[flags] ||= []) << Unit.new(pos, name, ir, member, helpers, slim, owner, nil, false, nil, nil)
      end
    end
    seen = {}
    objects.each do |i|
      r = real(cmd[i])
      next if seen[r]
      seen[r] = true
      add.(i, cmd[i], nil, [r], stored_units(File.binread(cmd[i])))
    end
    return cmd if groups.empty? && archives.empty? && cmd.none? { |a| a.start_with?("-l") }

    traced = trace_link(cmd, dir)
    if traced.nil? && link_fails?(cmd, dir, groups)
      note("the link fails without -flto too: nothing is compiled for it")
      return cmd
    end
    note("the link with a map did not succeed: archives are not looked into and nothing is made internal") unless traced
    files, taken, included = traced || [[], {}, {}]
    # the archive members this link takes that carry IR
    by_archive = {}
    cmd.each_with_index { |a, i| by_archive[real(a)] ||= i if archives.include?(i) }
    # -lNAME that the linker resolved to an archive: the one traced libNAME.a, when there is exactly one
    cmd.each_with_index do |a, i|
      next unless a =~ /\A-l(.+)\z/ && i > 0 && !WITH_ARG.include?(cmd[i - 1])
      found = taken.keys.select { |f| File.basename(f) == "lib#{Regexp.last_match(1)}.a" }
      next unless found.size == 1 && !by_archive.key?(found[0])
      by_archive[found[0]] = i
      archives << i
    end
    by_archive.each_key do |ar|
      next unless File.binread(ar, 8) == "!<thin>\n"
      names = (ar_members(ar) || []).map(&:first).select { |m| included[real(File.expand_path(m, File.dirname(ar)))] }
      taken[ar] = names unless names.empty?
    end
    tables = {}
    taken.each do |ar, members|
      at = by_archive[ar]
      next unless at   # a start file's or the compiler's own archive: not rewritten
      table = ar_members(ar)
      next unless table && table.map(&:first).uniq.size == table.size   # two members of one name: left alone
      tables[ar] = table
      table.each do |entry|
        name = entry[0]
        next unless members.include?(name) || members.include?(File.basename(name))
        data = ar_read(ar, entry)
        add.(at, "#{File.basename(ar)}(#{File.basename(name)})", [ar, name], [ar, name], stored_units(data)) if data
      end
    end
    return cmd if groups.empty?

    why_not = export_reason(cmd)
    why_not ||= "the link with a map did not succeed" unless traced
    note("no definition is made internal (#{why_not})")  if why_not
    place = Hash.new { |h, k| h[k] = [] }   # position => the objects that go there
    failed = false
    groups.each_with_index do |(flags, units), g|
      flags = c_flags(flags, units)
      units = units.sort_by.with_index { |u, k| [u.pos, k] }   # the link's order
      units.each_with_index do |u, k|
        u.path = File.join(dir, "g#{g}u#{k}.ir")
        File.binwrite(u.path, u.ir)
      end
      # the vector helpers of a unit: an object of its own in the link, after the unit's code
      helper = {}.compare_by_identity   # (a Unit is a Struct: equal by value, and its fields change)
      units.each_with_index do |u, k|
        next unless u.helpers
        helper[u] = File.join(dir, "g#{g}u#{k}.vh.o")
        File.binwrite(helper[u], u.helpers)
      end
      # The names that must stay external for a set of units: what every file of the link but those units defines or
      # refers to. A file some of whose units are outside the set counts whole (it names what its other units name).
      named_list = lambda do |set|
        skip = {}
        own = {}
        set.each do |u|
          if u.member
            (skip[u.member[0]] ||= {})[File.basename(u.member[1])] = true
            # (a thin archive's member is a file of the trace itself)
            own[real(File.expand_path(u.member[1], File.dirname(u.member[0])))] = true if tables[u.member[0]].any? { |e| e[1].nil? }
          else own[u.owner[0]] = true
          end
        end
        named = named_symbols(files.reject { |f| own[f] } + set.map { |u| helper[u] }.compact, skip)
        exported = exported_symbols(File.join(dir, "trace.out"))
        next nil unless named && exported
        scripts = script_names(cmd)
        next nil unless scripts
        named.merge!(exported)
        named.merge!(scripts)
        named["main"] = true if @apple   # (the linker's entry point: no start file refers to it)
        list = File.join(dir, "lto#{g}.named")
        File.write(list, named.keys.join("\n") + "\n")
        list
      end
      # -flto=thin: no merge. The units are compiled each by itself with imports, and their objects joined.
      if ENV["NFCXX_LTO_MODE"] == "thin" && units.size >= 2 && !@whole
        obj = File.join(dir, "lto#{g}.o")
        list = why_not ? nil : named_list.(units)
        why = compile_thin(units.map(&:path), flags, obj, File.join(dir, "lto#{g}"), list)
        if why.nil?
          units.each { |u| u.joined = true }
          place[units[0].pos].push(*link_words(cmd, obj), *units.map { |u| helper[u] }.compact)
          units.each { |u| note("#{u.label}: compiled with its imports") }
          next
        end
        note("thin: not done (#{why}); the units are merged")
      end
      # The merge: the units that can join are found by merging. A unit the merge leaves out is one of the link's other
      # files, and so is every unit of a file that has such a unit (the file stays whole), so the merge runs again without
      # them until every unit it is given joins.
      active = units
      merged = File.join(dir, "lto#{g}.ir")
      internal = nil
      direct = nil
      5.times do
        if active.size < 2
          active.each { |u| u.why ||= "no other object with the same code options to merge it with" }
          active = []
          break
        end
        list = why_not ? nil : named_list.(active)
        note("nm failed on a file of the link, or a linker script could not be read whole: no definition is made internal") if !why_not && list.nil?
        report, st = merge_cmd(merged, active.map(&:path), list ? ["--internalize=#{list}"] : [])
        lines = report.lines.map(&:chomp)
        ok = []
        active.each_with_index do |u, k|
          if lines[k].to_s.start_with?("merged ") then ok << u
          else u.why = lines[k].to_s.sub(/\Aleft [^:]*: /, "")
          end
        end
        if st.exitstatus != 0
          active = []
          break
        end
        in_ok = {}.compare_by_identity
        ok.each { |u| in_ok[u] = true }
        whole = units.group_by(&:owner).select { |_, us| us.all? { |u| in_ok[u] } }
        ok = ok.select { |u| whole.key?(u.owner) || u.slim }   # (a slim unit is compiled in any case: it may join alone)
        in_ok.clear
        ok.each { |u| in_ok[u] = true }
        internal = report[/^internal (\d+)/, 1]
        direct = report[/^virtual (\d+)/, 1]
        if ok.size == active.size
          break
        end
        active.each { |u| u.why ||= "another unit of its object is left" unless in_ok[u] }
        active = ok
        internal = nil
      end
      unless active.empty?
        obj = File.join(dir, "lto#{g}.o")
        err = compile_module(merged, flags, obj)
        if err
          warn("nfcxx: -flto: the merged module did not compile (#{err}); linking the objects as they are")
          active.each { |u| u.why = "the merged module did not compile" }
          active = []
        else
          active.each { |u| u.joined = true }
          place[active[0].pos].push(*link_words(cmd, obj), *active.map { |u| helper[u] }.compact)
          note("#{internal} definitions made internal") if internal
          note("#{direct} virtual calls have one known target") if direct
        end
      end
      # a slim unit that did not join has no code yet: compiled alone, several at a time
      alone = units.select { |u| u.slim && !u.joined }
      queue = alone.dup
      workers = [[Etc.nprocessors, alone.size].min, 1].max.times.map do
        Thread.new do
          while (u = queue.shift)
            obj = "#{u.path.delete_suffix(".ir")}.o"
            err = compile_ir(u.path, c_flags(flags, [u]), obj)
            if err
              warn("nfcxx: -flto: #{u.label}: its IR did not compile (#{err}), and the object has no code (-fno-fat-lto-objects)")
              failed = true
            else
              u.obj = obj
            end
          end
        end
      end
      workers.each(&:join)
      alone.each { |u| place[u.pos].push(u.obj, *[helper[u]].compact) if u.obj }
      units.each do |u|
        note(u.joined ? "#{u.label}: merged" : "#{u.label}: #{u.slim ? "compiled alone" : "left as it is"} (#{u.why})")
      end
    end
    return nil if failed   # a slim unit has no code: there is nothing to link in its place

    all = groups.values.flatten
    # a file whose units are all in the link by other objects now is gone from the command
    gone = all.group_by(&:owner).select { |_, us| us.all? { |u| u.joined || u.obj } }
    # an archive some of whose members are gone: a copy without them takes its place
    copies = {}
    ar_tool = tool("ar")
    gone.keys.select { |o| o.size == 2 }.group_by(&:first).each_with_index do |(ar, owners), n|
      names = owners.map { |o| o[1] }
      copy = File.join(dir, "a#{n}", File.basename(ar))
      FileUtils.mkdir_p(File.dirname(copy))
      ok = if tables[ar].any? { |e| e[1].nil? }
             # a thin archive names its members' files: a new one of the members that stay, by their full paths
             rest = tables[ar].map(&:first).reject { |m| names.include?(m) }.map { |m| File.expand_path(m, File.dirname(ar)) }
             rest.empty? ? (copy = nil; true) : system(ar_tool, "rcsT", copy, *rest, err: File::NULL)
           else
             FileUtils.cp(ar, copy)
             if !system(ar_tool, "d", copy, *names, err: File::NULL) then false
             elsif @apple && names.size == tables[ar].size then (copy = nil; true)   # (Apple's ar leaves a file without members)
             else !@apple || system("ranlib", copy, err: File::NULL)
             end
           end
      unless ok
        warn("nfcxx: -flto: ar could not rewrite #{ar}; linking the command as it is")
        return cmd
      end
      copies[ar] = [copy]
    end
    out = []
    cmd.each_with_index do |a, i|
      out.concat(place[i]) if place.key?(i)
      if archives.include?(i)
        ar = by_archive.key(i)
        out.concat(copies.key?(ar) ? copies[ar].compact : [a])
      elsif !gone.key?([real(a)]) || !objects.include?(i)
        out << a
      end
    end
    out
  end

  def main(argv)
    args = argv.dup
    # --parts=OPT.ir --obj=OBJ --dir=TMP [--cut=N] -- CODE-OPTION...: OPT.ir, a module after the IR passes, compiled to OBJ in
    # parts (parts_of); --cut=N: the passes wrote its N parts already, TMP/u.pK.ir, and OPT.ir is not read. Status 0 done; 3 not done this way (the reason on standard error with NFCXX_LTO_VERBOSE=1), and the caller
    # compiles the module whole.
    if args[0].to_s.start_with?("--parts=")
      opt = args.shift.delete_prefix("--parts=")
      obj = args.shift.to_s.delete_prefix("--obj=")
      dir = args.shift.to_s.delete_prefix("--dir=")
      cut = args[0].to_s.start_with?("--cut=") ? args.shift.delete_prefix("--cut=").to_i : 0
      args.shift if args[0] == "--"
      jobs = (ENV["NFCXX_LTO_JOBS"] || Etc.nprocessors).to_i
      return 3 if jobs < 2 || ENV["NFCXX_LTO_PARTITIONS"] == "0"
      FileUtils.mkdir_p(dir)
      # (a build runs several compiles at once: fewer parts than a link's module gets; unit_parts of scripts/pathb-cc.rb)
      ENV["NFCXX_LTO_PARTITIONS"] ||= (jobs >= 16 ? 16 : [2 * jobs, 8].min).to_s
      # The least IR text of a unit that is cut (the functions' text without -g's locations, which the splitter measures)
      least = ENV["NFCXX_PARTS_MIN_IR"].to_s.empty? ? 1024 * 1024 : ENV["NFCXX_PARTS_MIN_IR"].to_i
      why = parts_of(opt, args, obj, File.join(dir, "u"), jobs, least, cut)
      return 0 if why.is_a?(Integer)
      warn("pathb-lto: the unit's code is generated in one piece (#{why})") if ENV["NFCXX_LTO_VERBOSE"] == "1"
      return 3
    end
    if args[0] == "--run"
      args.shift
      args.shift if args[0] == "--"
      return 2 if args.empty?
      return Dir.mktmpdir("nfcxx-lto") do |tmp|
        out = rewrite(args, tmp)
        next 1 unless out
        system(*out) ? 0 : ($?.exitstatus || 1)
      end
    end
    dir = nil
    dir = args.shift.delete_prefix("--dir=") if args[0].to_s.start_with?("--dir=")
    args.shift if args[0] == "--"
    if dir.nil? || dir.empty? || args.empty?
      warn("usage: pathb-lto.rb --dir=TMP [--] LINK-COMMAND...")
      return 2
    end
    out = rewrite(args, dir)
    return 1 unless out
    out.each { |a| $stdout.write(a, "\n") }
    0
  end
end

exit(PathbLto.main(ARGV)) if $PROGRAM_NAME == __FILE__
