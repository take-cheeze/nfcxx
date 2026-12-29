# frozen_string_literal: true
#
# `nfcxx --target=rv32i` (and rv32, with the M extension) and `nfcc` of the same: C and C++ for bare-metal 32-bit RISC-V, ILP32 with
# soft float (docs/notes/pathb-cg.md, "riscv32"). Each C or C++ source goes through Path B (scripts/pathb-cc.rb); riscv32-none-elf-g++
# (RV32_PREFIX) assembles and links, with whatever else was on the command line (objects, -T, -nostartfiles, -l ...).
require "rbconfig"
require "tmpdir"
require_relative "pathb-rv32"

def die(message, status = 2)
  warn("nfcxx: #{message}")
  exit(status)
end

# set by ./nfcc: .c sources are C, and a program of C only links with gcc
cc_driver = ENV["NFCXX_CSKY_C"] == "1"

# long double's helpers call the toolchain's libgcc, whose routines call one another by more than the ABI says (__umodsi3 takes
# the remainder that __udivsi3 leaves). A program may link others ahead of it (LiteX's compiler-rt), and then quad division is
# wrong: the helpers get their own copy of what they call, with local names. Without a libgcc for the target they stay as they are.
def seal_libgcc(cc, target, obj)
  own = IO.popen(["#{PathbRv32.prefix}nm", "-g", "--defined-only", obj], &:read).lines.map { |l| l.split.last }
  whole = "#{obj}.whole"
  unless system(cc, "-march=#{PathbRv32.march(target)}_zicsr", "-mabi=#{PathbRv32.abi(target)}", "-nostdlib", "-r", "-o", whole, obj, "-lgcc")
    warn("nfcxx: no libgcc for this target: long double takes the program's")
    return true
  end
  File.write("#{obj}.syms", own.join("\n") + "\n")
  system("#{PathbRv32.prefix}objcopy", "--keep-global-symbols=#{obj}.syms", whole, obj)
end

# The archive that every link gets: the helpers of long double (be/nfcxx_ldrt.c), of the atomic calls (be/nfcxx_atomic32.c) and
# of local statics on several harts (be/nfcxx_guard32.c),
# compiled by the toolchain. A link takes only what it calls. A source that the toolchain cannot compile (no C library headers)
# is left out, with a message.
def runtime(target, tmp)
  cc = "#{PathbRv32.prefix}gcc"
  objs = %w[nfcxx_ldrt nfcxx_atomic32 nfcxx_guard32].filter_map do |name|
    obj = File.join(tmp, "#{name}.o")
    ok = system(cc, "-march=#{PathbRv32.march(target)}_zicsr", "-mabi=#{PathbRv32.abi(target)}", "-O2", "-fno-strict-aliasing", "-ffunction-sections", "-fdata-sections",
                "-c", File.join(__dir__, "..", "be", "#{name}.c"), "-o", obj)
    warn("nfcxx: #{name}.c did not compile: the link goes on without it") unless ok
    ok = seal_libgcc(cc, target, obj) if ok && name == "nfcxx_ldrt"
    # (the archive is behind the program's libraries in the link, too late for the C library to serve it: it has its own)
    ok = system("#{PathbRv32.prefix}objcopy", "--redefine-sym", "memcpy=__nfcxx_rt_memcpy", "--redefine-sym", "abort=__nfcxx_rt_abort", obj) if ok
    ok ? obj : nil
  end
  return nil if objs.empty?

  lib = File.join(tmp, "libnfcxxrt32.a")
  system("#{PathbRv32.prefix}ar", "rcs", lib, *objs) ? lib : nil
end

args = ARGV.dup
target = nil
abi = nil
march = nil
compile_only = false
out = nil
front = []   # options of the compile
link = []    # everything the link takes, in order: a source is replaced by its object
sources = {} # index into link => source
asm = {}     # index into link => assembly source
lto = ENV["NFCXX_LTO"] == "1"
deps = []    # -MD, -MP and their kind: the toolchain's preprocessor writes each object's dependency file
dep_file = nil
until args.empty?
  a = args.shift
  case a
  when /\A--target=(rv32[ifd]?)\z/ then target = Regexp.last_match(1)
  when /\A-mabi=(ilp32[fd]?)\z/ then abi = Regexp.last_match(1)
  when /\A-march=(rv32i(2p\d)?(_?m(2p\d)?)?(_?a(2p\d)?)?(_?f(2p\d)?)?(_?d(2p\d)?)?(_?c(2p\d)?)?(_(zicsr|zifencei|zmmul|zaamo|zalrsc|zca|zcf|zcd)(\dp\d)?)*)\z/ then march = Regexp.last_match(1)
  when /\A-mabi=/, /\A-march=/ then die("--target=rv32, rv32i: #{a} is not supported")
  when "-c" then compile_only = true
  when "-MD", "-MMD", "-MP" then deps << a
  when "-MF" then dep_file = args.shift or die("-MF needs a file")
  when "-S", "-E", "--emit-c", "-shared", "-fno-fat-lto-objects" then die("--target=rv32, rv32i: #{a} is not supported")
  when "-flto", /\A-flto=/ then lto = true
  when "-fno-lto" then lto = false
  when "-ffat-lto-objects", "-fuse-linker-plugin" then nil
  when "-o" then out = args.shift or die("-o needs a file")
  when /\A-o(.+)\z/ then out = Regexp.last_match(1)
  when "-I", "-D", "-U", "-include", "-isystem", "-idirafter"
    v = args.shift or die("#{a} needs a value")
    front.push(a, v)
  when /\A-[IDU]./, /\A-isystem./, /\A-idirafter./, /\A-std=/, "-g", /\A-g[0-3]\z/, "-ffreestanding", "-nostdinc",
       "-funsigned-char", "-fsigned-char", "-fshort-wchar", /\A--ir-opt=/, /\A--keep=/
    front << a
  when "-fno-exceptions" then front << "--no_exceptions"
  when "-fno-rtti" then front << "--no_rtti"
  # Path B always optimizes; the headers ask by these macros
  when "-O0" then nil
  when "-Os", "-Oz" then front.push("--optsize", "-D__OPTIMIZE__", "-D__OPTIMIZE_SIZE__")
  when /\A-O/ then front.push("-D__OPTIMIZE__")
  when /\A-W[^l]/, "-w", "-Wall", "-fexceptions", "-ffunction-sections", "-fdata-sections", "-fomit-frame-pointer", "-fno-builtin",
       "-fno-common", "-fno-use-cxa-atexit", "-fno-threadsafe-statics", "-fno-stack-protector", "-no-pie",
       "-nostdinc++" # (the headers are the -isystem ones and the toolchain's, as without it)
    nil   # no effect on Path B
  when "-x" then die("--target=rv32, rv32i: -x is not supported")
  when /\.(c|cc|cpp|cxx|C)\z/
    a.start_with?("-") ? link << a : (sources[link.size] = a; link << nil)
  when /\A[^-].*\.[sS]\z/
    asm[link.size] = a
    link << a
  when "-L", "-l", "-T", "-u"
    link.push(a, args.shift.to_s)
  when /\A-(l|L|Wl,|T|u)./, "-nostartfiles", "-nostdlib", "-nodefaultlibs", "-static", "-N", /\A-specs=/, /\A--specs=/,
       /\.(o|a|ld)\z/
    link << a
  else
    die("--target=rv32, rv32i: unsupported option #{a}")
  end
end
# -mabi=ilp32f and ilp32d are the targets rv32f and rv32d; -march says which letters the machine has (A and C too, which only the
# assembler and the toolchain's libraries see)
if %w[rv32f rv32d].include?(target) && !abi
  abi = target == "rv32f" ? "ilp32f" : "ilp32d"
end
letters = march.to_s.sub(/\Arv32/, "").split("_").reject { |x| x.start_with?("z") }.join.gsub(/\d+p\d+/, "")
if %w[ilp32f ilp32d].include?(abi)
  die("--target=rv32i has no M extension: -mabi=#{abi} needs rv32") if target == "rv32i"
  need = abi == "ilp32f" ? "f" : "d"
  die("-mabi=#{abi} needs -march with M and #{need.upcase}, not #{march}") if march && !(letters.include?("m") && letters.include?(need))
  target = abi == "ilp32f" ? "rv32f" : "rv32d"
elsif letters.include?("f") || letters.include?("d")
  die("-march=#{march}: F and D are supported with -mabi=ilp32f or ilp32d only")
elsif march && target == "rv32" && !letters.include?("m")
  die("-march=#{march}: --target=rv32 is RV32IM; use --target=rv32i")
end
ENV["NFCXX_RV32_MARCH"] = march if march
die("no input files") if sources.empty? && link.empty?
die("-o with -c takes one source") if compile_only && out && sources.size + asm.size > 1

# (pathb-cc.rb: the object also carries the unit's IR; scripts/pathb-lto.rb merges them at the link)
ENV["NFCXX_LTO"] = lto ? "1" : "0"
pathb_cc = File.join(__dir__, "pathb-cc.rb")
status = 0
Dir.mktmpdir("nfcxx-rv32") do |tmp|
  sources.each do |i, src|
    stem = File.basename(src).sub(/\.[^.]*\z/, "")
    obj = if compile_only then out || "#{stem}.o"
          else File.join(tmp, "#{i}-#{stem}.o")
          end
    opts = front.dup
    # .c compiled by nfcxx is C++, as with the host targets; nfcc compiles it as C
    opts.unshift("-std=c11") if src.end_with?(".c") && opts.none? { |o| o.start_with?("-std=") } && cc_driver
    system(RbConfig.ruby, pathb_cc, "--target=#{target}", *opts, src, "-o", obj)
    unless $?.success?
      status = $?.exitstatus || 1
      break
    end
    link[i] = obj
    next if (deps & %w[-MD -MMD]).empty?

    # the options that decide which files are read
    pp = []
    front.each_with_index do |o, n|
      pp << o if o.match?(/\A(-[IDU]|-isystem|-idirafter|-std=|-nostdinc\z|-include)/) || (n > 0 && %w[-I -D -U -include -isystem -idirafter].include?(front[n - 1]))
    end
    cxx = !(cc_driver && src.end_with?(".c"))
    ok = system("#{PathbRv32.prefix}#{cxx ? "g++" : "gcc"}", "-march=#{PathbRv32.march(target)}", "-mabi=#{PathbRv32.abi(target)}", *pp,
                deps.include?("-MMD") ? "-MM" : "-M", *(deps & %w[-MP]), "-MT", obj, "-MF", dep_file || obj.sub(/(\.[^.\/]*)?\z/, ".d"), src)
    unless ok
      status = 1
      break
    end
  end
  next if status != 0
  if compile_only
    # assembly is the toolchain's own, and so are its options (-MD, -D, -I ...)
    asm.each_value do |src|
      unless system("#{PathbRv32.prefix}gcc", "-march=#{PathbRv32.march(target)}_zicsr_zifencei", "-mabi=#{PathbRv32.abi(target)}", "-c", *front.grep_v(/\A(--|-O|-D__OPTIMIZE)/), *deps,
                    src, "-o", out || "#{File.basename(src, ".*")}.o")
        status = 1
        break
      end
    end
    next
  end

  gxx = !(cc_driver && sources.values.all? { |s| s.end_with?(".c") })
  lib = runtime(target, tmp)
  # (with -nostdlib the helpers still need libgcc's, after them)
  libs = lib ? [lib, *(link.include?("-nostdlib") || link.include?("-nodefaultlibs") ? ["-lgcc"] : [])] : []
  cmd = ["#{PathbRv32.prefix}#{gxx ? "g++" : "gcc"}", "-march=#{PathbRv32.march(target)}", "-mabi=#{PathbRv32.abi(target)}", *link, *libs, "-o", out || "a.out"]
  if lto
    text, st = Open3.capture2(RbConfig.ruby, File.join(__dir__, "pathb-lto.rb"), "--dir=#{File.join(tmp, "lto")}", "--", *cmd)
    unless st.success?
      status = st.exitstatus || 1
      next
    end
    cmd = text.split("\n")
  end
  system(*cmd)
  status = $?.exitstatus || 1
end
exit(status)
