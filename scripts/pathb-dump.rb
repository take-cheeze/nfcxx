#!/usr/bin/env ruby
# Path B: print the lowered IL of a C++ file as s-expressions (stage 1, see be/nfcxx_be.h for the format), or
# with --ir the mid-level IR (stage 2, see docs/notes/pathb-stage2.md). Runs the harness front end
# (build/pathb, from scripts/setup-pathb.sh) from the EDG base dir, with the same flags as the nfcxx --emit-c
# branch. Front-end errors go to stderr and give a non-zero exit status.
# Usage: scripts/pathb-dump.rb [--ir] [-std=c++NN | -std=cNN] [-Idir] [-Dmacro] [-Umacro] [--freestanding] file.cpp...
# The options are those of scripts/pathb-dump (bash), which this ports to Ruby: the same options, the same front-end
# command line, the same environment settings. Hosted by default, with the host's include directories (scripts/host-sys.rb).
require "open3"
require "tmpdir"
require "fileutils"
require_relative "host-sys"

ROOT = File.expand_path("..", File.expand_path(File.dirname(__FILE__)))   # (__FILE__ is $0 here; a compiled build has its source's)

def die(message, status = 2)
  warn message
  exit status
end

cpfe = ENV["PATHB_CPFE"].to_s.empty? ? File.join(ROOT, "build", "pathb", "cmake", "bin", "cpfe") : ENV["PATHB_CPFE"]
base = ENV["PATHB_BASE"].to_s.empty? ? File.join(ROOT, "build", "pathb", "edg-base") : ENV["PATHB_BASE"]
die("pathb-dump: harness not built; run scripts/setup-pathb.sh") unless File.executable?(cpfe)

std = ""
gnu_std = false   # -std=gnu++NN, -std=gnuNN: not EDG's strict mode, which defines __STRICT_ANSI__ and has no 1.0i
user_gnu = []
fe_dialect = "g++"
files = []
given_dirs = []       # the include directories and the forced includes as given (HostSys.file_spelling)
given_includes = []
user_opts = []
mode = "il"
pch_create = nil
pch_use = nil
pch_verbose = false
hosted = ENV["PATHB_HOSTED"].to_s.empty? ? "1" : ENV["PATHB_HOSTED"]
target = ""
eh_runtime = false
cuda_device = !ENV["NFCXX_PATHB_CUDA"].to_s.empty?
nostdinc = false
cxx_opts = []   # of C++ only
isys = []
idafter = []
# the front end's environment settings (ENV's, which it inherits, plus these; nil unsets): given to its system call, not
# written to ENV, which a compiled build (scripts/nfcxx-mrbbc.rb) cannot change
env = {}

args = ARGV.dup
preprocess = false
i = 0
need = lambda do |what|
  i += 1
  die("pathb-dump: #{what}") unless i < args.size
  args[i]
end
while i < args.size
  arg = args[i]
  case arg
  when "--ir" then mode = "ir"
  when "--no-emit" then mode = "none"
  when "--preprocess"   # EDG's -E on stdout, with the compile's options (the compile cache's key)
    mode = "none"
    preprocess = true
  when /\A--create[-_]pch=/ then pch_create = HostSys.abs_path(arg.sub(/\A--create[-_]pch=/, ""))
  when /\A--use[-_]pch=/ then pch_use = HostSys.abs_path(arg.sub(/\A--use[-_]pch=/, ""))
  when "--pch-verbose", "--pch_verbose" then pch_verbose = true
  when "--stats" then env["NFCXX_PATHB_STATS"] = "1"
  when "--ir-loc" then env["NFCXX_IR_LOC"] = "1"
  when "--ir-scopes" then env["NFCXX_IR_SCOPES"] = "1"
  when "--ir-fresh" then env["NFCXX_IR_FRESH"] = "1"
  when "--ir-noinline" then env["NFCXX_IR_NOINLINE"] = "1"
  when "--borrow" then env["NFCXX_PATHB_BORROW"] = "1"
  # --borrow-out=FILE: what --borrow --ir-loc prints goes to FILE besides, from the same parse (be/nfcxx_ir.c nfcxx_ir_back_end)
  when /\A--borrow-out=/ then env["NFCXX_IR_BORROW_OUT"] = HostSys.abs_path(arg.delete_prefix("--borrow-out="))
  when "--proof"
    env["NFCXX_IR_PROOF"] = "1"
    env["NFCXX_IR_NSW"] = "1"
    env["NFCXX_IR_LOC"] = "1"
    env["NFCXX_IR_SCOPES"] = "1"
  when /\A--sanitize=/ then env["NFCXX_IR_SANITIZE"] = arg.delete_prefix("--sanitize=")
  when /\A--overflow=/ then env["NFCXX_IR_OVERFLOW"] = arg.delete_prefix("--overflow=")
  # --nsw: signed + - * that C++ leaves undefined on overflow are nadd, nsub, nmul (be/nfcxx_ir.c ir_nsw; the CUDA device
  # pass gives it, scripts/nfcxx-cuda-device.rb)
  when "--nsw" then env["NFCXX_IR_NSW"] = "1"
  # --openmp: `#pragma omp` lines are lowered (be/nfcxx_omp.h), and _OPENMP is what g++ -fopenmp has
  when "--openmp"
    env["NFCXX_IR_OPENMP"] = "1"
    user_opts << "-D_OPENMP=201511"
  when "--cuda-device" then cuda_device = true
  when "--freestanding" then hosted = "0"
  when "--eh-runtime" then eh_runtime = true
  when "--cuda" then user_opts << "--cuda"
  when "--cppamp", "-fcppamp" then cxx_opts << "--cppamp"
  when "-fcppamp-device" then cxx_opts << "--cppamp_device"   # sycl-build.rb's device pass (3rd/edg)
  when /\A--target=/ then target = arg.delete_prefix("--target=")
  when "--target"
    i += 1
    die("pathb-dump: --target needs a name") unless i < args.size
    target = args[i]
  when /\A-std=(c|gnu)\+\+/
    std = "--c++#{arg.sub(/\A-std=(c|gnu)\+\+/, "")}"
    gnu_std = arg.start_with?("-std=gnu")
  when "-std=gnu89", "-std=gnu99", "-std=gnu11", "-std=gnu17", "-std=gnu18", "-std=gnu23"
    std = "--c#{arg.delete_prefix("-std=gnu")}"
    gnu_std = true
  when "-std=c89", "-std=c99", "-std=c11", "-std=c17", "-std=c18", "-std=c23"
    std = "--#{arg.delete_prefix("-std=")}"
    gnu_std = false
  when /\A-std=/ then die("pathb-dump: unknown standard #{arg.delete_prefix("-std=")}")
  when /\A-I./
    given_dirs << arg.delete_prefix("-I")
    user_opts << "-I#{HostSys.abs_path(arg.delete_prefix("-I"))}"
  when /\A-[DU]./ then user_opts << arg
  when "--modules" then user_opts << "--modules"
  when "--modules_directory", "--create_module_interface"
    v = need.("#{arg} needs a path")
    user_opts << arg << HostSys.abs_path(v)
  when "-funsigned-char", "-fno-signed-char" then user_opts.push("--unsigned_chars", "-U__CHAR_UNSIGNED__", "-D__CHAR_UNSIGNED__=1")
  when "-fsigned-char", "-fno-unsigned-char" then user_opts.push("--signed_chars", "-U__CHAR_UNSIGNED__")
  when "-nostdinc" then nostdinc = true
  when "-ftrivial-auto-var-init=zero" then env["NFCXX_IR_AUTO_INIT"] = "zero"
  when "-ftrivial-auto-var-init=pattern" then env["NFCXX_IR_AUTO_INIT"] = "pattern"
  when "-ftrivial-auto-var-init=uninitialized" then env["NFCXX_IR_AUTO_INIT"] = nil
  when "-isystem", "-idirafter"
    v = need.("#{arg} needs a directory")
    given_dirs << v
    (arg == "-isystem" ? isys : idafter) << "--sys_include=#{HostSys.abs_path(v)}"
  when /\A-isystem./ then isys << "--sys_include=#{HostSys.abs_path(arg.delete_prefix("-isystem"))}"
  when /\A-idirafter./ then idafter << "--sys_include=#{HostSys.abs_path(arg.delete_prefix("-idirafter"))}"
  when "-fshort-wchar"
    user_opts.push("--diag_suppress=predef_macro_redefined", "-D__WCHAR_TYPE__=short unsigned int", "-D__WCHAR_MAX__=0xffff",
                   "-D__WCHAR_MIN__=0", "-D__WCHAR_WIDTH__=16", "-D__SIZEOF_WCHAR_T__=2")
  when "-ffreestanding" then user_opts.push("--diag_suppress=predef_macro_redefined", "-D__STDC_HOSTED__=0")
  when /\A--diag_/ then user_opts << arg
  when "--no_rtti", "--no_exceptions", "--no_char8_t", "--char8_t" then cxx_opts << arg   # nfcxx -fno-rtti, -fno-exceptions, ...
  when "--short_enums", "--unsigned_bit_fields", /\A--pack_alignment=/ then user_opts << arg
  # C++26 static reflection in EDG (docs/notes/reflection.md): nfcxx -freflection reaches here as --set_flag=reflection
  when "-freflection", "--set_flag=reflection" then user_opts << "--set_flag=reflection" unless user_opts.include?("--set_flag=reflection")
  when "-include"
    v = need.("-include needs a file")
    given_includes << v if File.exist?(v)
    # gcc looks for FILE in the working directory first, then along the include path (-I, -isystem): a name that is not
    # there is left as it is for the front end to search
    abs_inc = File.exist?(v) ? HostSys.abs_path(v) : v
    user_opts.push("--preinclude", abs_inc)
    # Auto-use an EDG precompiled header beside -include FILE (FILE.gch) when present and no explicit PCH option was given
    if pch_create.nil? && pch_use.nil? && ENV["NFCXX_NO_PCH"] != "1" && File.exist?(v)
      gch = "#{abs_inc}.gch"
      if File.file?(gch) && (File.open(gch, "rb") { |fh| fh.read(18) } rescue nil) == "EDG C/C++ version "
        pch_use = gch
      end
    end
  when /\A--gnu[-_]version=/ then user_gnu = ["--gnu_version=#{arg.sub(/\A--gnu[-_]version=/, "")}"]
  # the front end's own limit on constexpr call nesting (default 256): 1 stops its interpreter from folding a large
  # container initializer, which crashes it under C++20 and later (docs/notes/pathb-borrowck.md, "Front-end crashes")
  when /\A--max_depth_constexpr_call=\d+\z/, /\A--pending_instantiations=\d+\z/ then user_opts << arg
  when "-Wno-narrowing" then user_opts.push("--diag_warning=narrowing_conversion")
  when "--dialect=g++" then fe_dialect = "g++"
  when "--dialect=clang" then fe_dialect = "clang"
  when /\A--dialect=/ then die("pathb-dump: unknown dialect #{arg.delete_prefix("--dialect=")}")
  when "-w" then user_opts << "-w"
  when /\A-W/ then nil
  else files << arg
  end
  i += 1
end
die("pathb-dump: no input files") if files.empty?
if preprocess   # read the headers, not a precompiled one
  pch_create = pch_use = nil
  user_opts.reject! { |o| o.start_with?("--create_pch=", "--use_pch=") }
  user_opts << "-E"
end

# The language: C for a C standard, or for .c files without -std; else C++ (C++23 by default).
std = (files[0].end_with?(".c") ? "--c17" : "--c++23") if std.empty?
if std.start_with?("--c++")
  lang = "c++"
  dialect = "--g++"
  user_opts.concat(cxx_opts)
else
  lang = "c"
  dialect = "--gcc"
end

# --dialect=clang (C++ only): EDG's clang mode; the front end gets --clang_version instead of the GNU version
clang_opts = []
if fe_dialect == "clang" && lang == "c++"
  dialect = "--clang"
  cv = HostSys.clang_version
  clang_opts = ["--clang_version=#{cv}"] if cv
end

# macOS: another unit's thread_local is reached through the wrapper _ZTW which that unit defines, as with clang
env["NFCXX_IR_TLS_WRAPPERS"] = "1" if RUBY_PLATFORM.include?("darwin") && target.empty? && lang == "c++"

# arm64 hosts: the ABI's va_list (scripts/setup-pathb.sh). Not for the x86-64 code of an Intel Mac, whose va_list is the System V one
if target.empty? && !cuda_device && RUBY_PLATFORM.match?(/aarch64|arm64/) && !ENV["PATHB_QBE_TARGET"].to_s.start_with?("amd64")
  if RUBY_PLATFORM.include?("darwin")
    env["NFCXX_IR_VA_LIST"] = "pointer"
    env["NFCXX_IR_VALIST_PTR"] = "1"
  else
    env["NFCXX_IR_VA_LIST"] = "aapcs64"
  end
end

target_opts = []
# mingw64 (Windows x64, docs/notes/pathb-windows.md) may be hosted: the headers are MinGW-w64's, as its g++ sees them
# (NFCXX_CXX / NFCXX_CC default to x86_64-w64-mingw32-g++ / -gcc for the include list and the GNU version).
mingw = target == "mingw64"
if mingw
  $host_sys_cxx = "x86_64-w64-mingw32-g++"
  $host_sys_cc = "x86_64-w64-mingw32-gcc"
end
# csky (bare-metal CK803): the front end's linux_csky target, hosted with csky-elf-g++'s newlib and libstdc++ headers
# (NFCXX_CXX / NFCXX_CC default to the toolchain's, found through CSKY_PREFIX)
csky = target == "csky"
if csky
  target = "linux_csky"
  prefix = ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]
  $host_sys_cxx = "#{prefix}g++"
  $host_sys_cc = "#{prefix}gcc"
end
# rv32, rv32i, rv32f and rv32d (bare-metal RISC-V, ILP32): the front end's linux_riscv32 target, hosted with riscv32-none-elf-g++'s
# (RV32_PREFIX) headers, and with that compiler's predefined macros in place of the front end's
rv32 = %w[rv32 rv32i rv32f rv32d].include?(target)
if rv32
  require_relative "pathb-rv32"
  march = PathbRv32.march(target)
  abi = PathbRv32.abi(target)
  target = "linux_riscv32"
  $host_sys_cxx = "#{PathbRv32.prefix}g++"
  $host_sys_cc = "#{PathbRv32.prefix}gcc"
  $host_sys_flags = ["-march=#{march}", "-mabi=#{abi}"]
end
unless target.empty?
  die("pathb-dump: --target needs --freestanding (the host's library headers are the host target's)") unless hosted == "0" || mingw || csky || rv32
  die("pathb-dump: no predefined macros for target '#{target}' in #{base}") unless File.directory?("#{base}/lib_#{target}")
  # plain char is signed everywhere but on csky
  target_opts = ["--target", target, csky || rv32 ? "--unsigned_chars" : "--signed_chars"]
  env["NFCXX_IR_VALIST_PTR"] = "1" if target == "linux_i686" || mingw || csky || rv32   # va_list is a char* (i386, Windows x64, csky)
  env["NFCXX_IR_RV32"] = "1" if rv32   # inline asm: RISC-V's constraints and register names
  env["NFCXX_IR_CSKY_BUILTINS"] = "1" if csky   # __builtin_setjmp, longjmp and unwind_init (QBE's csky/emit.c)
  env["NFCXX_IR_STRICT_ALIGN"] = "1" if csky || rv32   # a misaligned load or store traps: packed members go byte by byte
end

sys_inc = isys.dup
gnu_opts = []
cuda_device_opts = cuda_device ? ["--cuda", "--no_exceptions"] : []
# a device unit's `const T *__restrict__` parameters are marked (noalias-ro): the PTX emitter reads them with ld.global.nc
env["NFCXX_IR_RESTRICT"] = "1" if cuda_device
# a device unit: every inline asm is PTX, and a bit-field access is printed as shifts and masks (be/nfcxx_ir.c)
env["NFCXX_IR_DEVICE"] = "1" if cuda_device
# Hosted, or --eh-runtime: the program links EDG's runtime; with per-thread EH state (the eh-tls marker), the EH variables are thread-local
edg_build = ENV["EDG_BUILD"].to_s.empty? ? File.join(ROOT, "build", "edg") : ENV["EDG_BUILD"]
eh_tls = []
eh_tls = ["--nfcxx_eh_thread_local"] if !csky && !rv32 && (hosted != "0" || eh_runtime) && File.file?(File.join(edg_build, "eh-tls"))
if hosted != "0"
  sys_inc.concat(HostSys.sys_includes(lang).map { |d| "--sys_include=#{d}" }) unless nostdinc
  # CUDA_HOME's include directory (the CUDA runtime headers) after the host's, as nvcc puts it: a .cu file's host copy includes
  # cuda_runtime.h, which is not in the host's directories when the toolkit is outside them
  cuda_home = ENV["CUDA_HOME"].to_s
  sys_inc << "--sys_include=#{File.join(cuda_home, "include")}" unless nostdinc || cuda_home.empty? || !Dir.exist?(File.join(cuda_home, "include"))
  gnu = HostSys.gnu_version
  gnu_opts = ["--gnu_version=#{gnu}"] if gnu
end
# clang mode: the clang version replaces the host's GNU version (and --gnu-version)
if !clang_opts.empty?
  gnu_opts = clang_opts
elsif !user_gnu.empty?
  user_opts.concat(user_gnu)
end
sys_inc.concat(idafter)
# The compiler's own include directories (real paths): a system-header function elsewhere (a program header with
# #pragma GCC system_header, a -isystem directory) is marked (user-system), and the borrow checker does not trust it by name.
unless nostdinc || hosted == "0"
  tc = HostSys.sys_includes(lang).map { |d| File.realpath(d) rescue nil }.compact.uniq
  cuda_inc = File.join(ENV["CUDA_HOME"].to_s, "include")
  tc << File.realpath(cuda_inc) if !ENV["CUDA_HOME"].to_s.empty? && Dir.exist?(cuda_inc)
  env["NFCXX_PATHB_TOOLCHAIN_DIRS"] = tc.join(":")
end

# The feature-test macros of the host's C library: _DARWIN_C_SOURCE on Darwin, _POSIX_SOURCE elsewhere
uname_s = Open3.capture2("uname", "-s")[0].chomp
uname_m = Open3.capture2("uname", "-m")[0].chomp
posix_def = uname_s == "Darwin" ? ["-D_DARWIN_C_SOURCE", "-U__BLOCKS__"] : ["-D_POSIX_SOURCE"]
posix_def = [] if gnu_std && lang == "c" && uname_s != "Darwin"   # as gcc: glibc gives its default set of names only when none is asked for
posix_def = ["--preinclude", "#{ROOT}/lib/pathb/mingw64_macros.h"] if mingw
posix_def = [] if csky   # newlib declares POSIX by default, as under csky-elf-gcc
posix_def = ["--preinclude", "#{ROOT}/lib/pathb/csky_macros.h"] if csky
if rv32
  macros_dir = Dir.mktmpdir("pathb-rv32")
  at_exit { FileUtils.rm_rf(macros_dir) }
  File.write("#{macros_dir}/macros.h", PathbRv32.macros($host_sys_flags, lang))
  posix_def = ["--preinclude", File.realpath("#{macros_dir}/macros.h")]
end
# Hosted on Darwin: the SDK's libc++ needs the Darwin feature-test macros, clang's feature macros and an empty features.h
darwin_opts = []
if hosted != "0" && uname_s == "Darwin"
  posix_def = ["-D_DARWIN_C_SOURCE", "-U__BLOCKS__"]
  darwin_opts = ["--preinclude", "#{ROOT}/lib/pathb/clang_macros.h", "-I", "#{ROOT}/lib/pathb/darwin-include"]
  darwin_opts << "-D_LIBCPP_ABI_ALTERNATE_STRING_LAYOUT" if uname_m == "arm64"
  darwin_opts << "-D__STRICT_ANSI__=1" unless gnu_std   # as clang under -std=c++NN; EDG defines it itself on Linux only
end
# Hosted on Linux aarch64: an empty math-vector header stands in for GCC's AdvSIMD/SVE one
if hosted != "0" && uname_s == "Linux" && (uname_m == "aarch64" || uname_m == "arm64")
  darwin_opts.push("-I", "#{ROOT}/lib/pathb/linux-aarch64-include")
end
if pch_create
  user_opts.push("--create_pch=#{pch_create}", pch_verbose ? "--pch_verbose" : "--no_pch_messages")
elsif pch_use
  user_opts.push("--use_pch=#{pch_use}", pch_verbose ? "--pch_verbose" : "--no_pch_messages")
end
env["NFCXX_PATHB_MODE"] = mode
# the front end adds the host's /usr/include last unless USR_INCLUDE names another: a header newlib or MinGW-w64 lacks is missing there
env["USR_INCLUDE"] = "#{base}/include" if csky || mingw || rv32
# The IR back end keeps the module's functions in a file in TMPDIR; the front end runs in the base dir, so make it absolute
env["TMPDIR"] = HostSys.abs_path(ENV["TMPDIR"]) unless ENV["TMPDIR"].to_s.empty?

status = 0
files.each do |file|
  # realpath: the file's own path resolved, or for a missing file its directory's resolved path (GNU realpath prints it too)
  f = if File.exist?(file) then File.realpath(file)
      else "#{File.realpath(File.dirname(file))}/#{File.basename(file)}" rescue File.expand_path(file)
      end
  env["NFCXX_FILE_SPELLING"] = HostSys.file_spelling([file, *given_includes], given_dirs)
  run = lambda do |used|
    cmd = [cpfe, *posix_def, *darwin_opts, "-D__CHAR_BIT__=8", std, *(gnu_std ? ["--no_strict_gnu"] : []), dialect, "--wdir", "/", "--diag_suppress=unrecognized_gcc_pragma", "--no_wrap_diagnostics", *gnu_opts, *used, *user_opts,
           *sys_inc, *target_opts, *cuda_device_opts, *eh_tls, "--sys_include=#{base}/include", f]
    system(env, *cmd, chdir: base)
    $?
  end
  # the templates this file uses are instantiated (C has none)
  ran = lang == "c" || preprocess ? run.call([]) : HostSys.used_templates { |used| run.call(used) }
  unless ran.success?
    status = ran.exitstatus || 1
    # a signal is no exit status: say so, since the front end printed nothing
    warn "pathb-dump: the front end crashed (signal #{ran.termsig}) on #{file}" if ran.signaled?
  end
end
exit status
