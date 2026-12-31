#!/usr/bin/env ruby
# The Ruby driver (docs/notes/driver-body-port.md). ./nfcxx is a shim that runs this script (stage B8, the switch).
# The stages not yet ported run in the bash body, tests/driver-body/nfcxx-oracle.sh (the frozen oracle), with the same arguments,
# environment, standard streams and status. Each stage moves a part of the flow here; the bash body is the reference the
# differential tests compare against.
#
#   ./nfcxx ARGS...      (runs: ruby scripts/nfcxx.rb ARGS...)

# Usage (moved here from the bash driver at the B8 switch):
# nfcxx: experimental C++ compiler driver.
#   Path A: C++ --(EDG front end)--> C --(host C compiler)--> executable
# Usage: nfcxx [--emit-c] [--backend=gcc|pathb] [--dialect=g++|clang] [--gnu-version=N] [--freestanding]
# Options are flags; most also have an NFCXX_* environment variable (listed with each), the fallback for build systems and
# scripts that cannot change a command line. When both are given the flag wins. Tool and host locations stay environment
# variables, as CC= does: NFCXX_GCC, NFCXX_CC, NFCXX_CXX, NFCXX_COSMOCC, NFCXX_SYSTEM_PATHS, NFCXX_SYS_INCLUDES,
# NFCXX_K1OM_ROOT, NFCXX_MACOS_SYSROOT, and the CUDA tuning variables (NFCXX_SM, NFCXX_CUDA_*, docs/notes/gpu.md).
#   Hosted (default): host C++ headers and GNU version from g++ (see scripts/host-sys.rb host_sys_includes below).
#              [-o out] [-std=c++NN] file.cpp...
#   pathb (default on x86-64 Linux, unless cosmo, --emit-c, --target, -E, -M or -shared is
#                  asked for; --backend=pathb, or NFCXX_PATH=b): EDG lowered IL -> typed IR -> tools/pathb-cg, no generated C. Hosted programs, and freestanding ones on x86-64 and aarch64 Linux and arm64 macOS.
#                  A program it does not build is built with the gcc backend instead (docs/notes/pathb-default.md).
#                  NFCXX_PATHB_FALLBACK=none: it is an error instead (docs/notes/reproducible.md).
#   gcc (default elsewhere, and for the options above): EDG's generated C through the host compiler (scripts/gcc-cc.rb)
#   gcc:           generated C -> gcc -O2 -fwrapv -fno-strict-aliasing
#                  Needs the Path B harness (scripts/setup-pathb.sh, PATHB_CPFE/PATHB_BASE); docs/notes/pathb-hosted.md.
#   --dialect:     EDG front-end mode (default g++; NFCXX_DIALECT overrides the default)
#   --ir-opt=LIST (NFCXX_IR_OPT): the Path B IR passes (docs/notes/pathb-ir-passes.md), a comma-separated list or none. Off by
#                  default for host code; a .cu file's device code runs inline,sroa unless it is set (--ir-opt=off turns them off).
#   --eh-unwind (NFCXX_EH_UNWIND=1): a throw runs the cleanups of the frames it unwinds in the system unwinder (gcc and Path B
#                  backends; docs/notes/eh-shim.md). --no-eh-unwind undoes it. --no-eh-shim (NFCXX_EHSHIM=0) links without the EH shim.
#   --instantiate=used|auto (NFCXX_INSTANTIATE): templates are instantiated in each unit that uses them (default) or by EDG's
#                  prelinker at link time (docs/notes/cxx-driver.md).
#   --promote-slots=on|off, --unroll=on|off, --struct-slots=on|off (NFCXX_PROMOTE_SLOTS, NFCXX_UNROLL, NFCXX_STRUCT_SLOTS = 0|1):
#                  the optimizations of a .cu file's device code (docs/notes/gpu.md); on by default.
#   --pathb-c=gcc (NFCXX_PATHB_C=gcc): with Path B, the .c inputs go through gcc-cc instead of Path B's C front end.
#   --gnu-version: GCC version the g++ front end emulates, e.g. 130000 (EDG default when unset)
#   -fsanitize=undefined|CHECK[,CHECK...]: the undefined behavior sanitizer (docs/notes/ubsan.md). Implies Path B, whose IR has the
#                  checks; a failing check prints "file:line: runtime error: ..." and aborts. -fno-sanitize=all turns it off.
#   file.php:      PHP 8.3 source (a subset): the PHP front end (tools/phpfe) and Path B build it; [-o out] [--emit-ir]
#                  [--keep-intermediates]. Built alone, with no other input. scripts/nfcxx-php.rb, docs/notes/php-pathb.md.
#   composer.json: a Composer project (installed), by the PHP route: [entry.php] [-o out]; the entry defaults to its "bin".
#   file.ml:       OCaml source: ocamlc 4.14 compiles it to bytecode, the OCaml front end (tools/ocamlbc) lowers all of it to
#                  Path B; [-o out] [--emit-ir] [--keep-intermediates]. Several .ml are one program, in link order; no other
#                  input. scripts/nfcxx-ocaml.rb, docs/notes/ocaml-pathb.md.
#   file.hs, .lhs: Haskell Main module, experimental: MicroHs (scripts/setup-microhs.sh) translates the program to C first, and a
#                  link gets MicroHs's runtime; --hs-runtime and -Xmhs OPT as with nfcc. docs/notes/haskell.md.
#   file.cpp2:     Cpp2 source, experimental: cppfront (build/cppfront, scripts/setup-cppfront.sh) translates it to C++ first.
#                  docs/notes/cpp2.md.
#   --trace=FILE: write a Chrome trace-event JSON file (open in ui.perfetto.dev); NFCXX_TRACE=FILE too.
#   --profile: instrument the program: Path B's hooks (pathb-cc.rb --profile, the default route) or, with the gcc backend,
#                  -finstrument-functions on the C compiles. Either links the profiler runtime (lib/prof). The run writes its
#                  profile to the file NFCXX_PROFILE names, and writes none when that is unset (docs/notes/profiler.md).
#   --profile-ir[=MODE][,STORAGE]: Path B only. A counter in each basic block and the source lines from the debug info:
#                  the run writes callgrind-format Ir per line to the file NFCXX_PROFILE_IR names at start-up (%p: the pid), and
#                  counts nothing when it is unset. The mode says where that switch is tested; STORAGE (tls, global, atomic)
#                  where the counters live: per thread by default, in globals with --pic (docs/notes/profile-ir.md).
#   --time-log=FILE (NFCXX_TIME_LOG=FILE): appends one line per stage, "SECONDS<Tab>CATEGORY<Tab>STAGE<Tab>SOURCE", to FILE; the compiles
#                  of a parallel build can share it (sort -rn FILE ranks them). A .cu file's stages are the rewriter's two
#                  passes, the device front end, the PTX emitter, ptxas, the embed step and the host compile (eccp).
#   --module-dir=DIR: where C++ module interface files (NAME.eifc) are written and read; the default is the directory of -o.
#                  A program with `export module` or `import` is built one source at a time (docs/notes/modules.md).
#   NFCXX_CUDA_HOST_SYMBOLS=FILE: internal (the second pass of a .cu compile, see "Kernel instances from the host
#                  compile" below): the demangled symbols of the first pass's output, for the device rewrite.
#   --keep-intermediates (NFCXX_KEEP_INTERMEDIATES=1): a compile and link keeps its intermediates (the .o files, <stem>.ii, <stem>.ti) in the
#                  temporary directory the driver names on stderr, instead of removing it on exit. A -c compile keeps
#                  <stem>.ii and <stem>.ti beside its object in any case: the link that follows reads them there.
#   -shared [-fPIC] [-rdynamic]: build a shared object (-shared implies -fPIC); -rdynamic exports an
#                  executable's symbols so a dlopen'd object can bind to them. See docs/notes/eval.md.
#   --bundle-libs [--bundle-exclude=NAME,...] [--bundle-only=NAME,...]: after the link, the shared libraries the output
#                  needs (libstdc++, libgcc_s, the program's own; never glibc) are copied into it, so it runs without them
#                  (tools/bundle, docs/notes/bundle.md). Executables and -shared objects.
#   --cuda-driver=auto|cudart|libcuda: a link that names libcuda (-lcuda, CMake's CUDA::cuda_driver path) reaches the
#                  CUDA driver API through libcudart instead (default auto; scripts/wrap.rb,
#                  docs/notes/cuda-driver.md); NFCXX_CUDA_DRIVER= for every command.
#   -c / *.o:      separate compilation: `nfcxx -c a.cpp -o a.o`, then `nfcxx a.o b.o -o x` links objects (docs/notes/multi-tu.md).
#   -fuse-ld=NAME (NFCXX_LD=NAME): link with that linker (mold, lld, gold, bfd; needs ld.NAME on PATH), with nfld, this
#     repository's (docs/notes/nfld.md), or with the host compiler's own (system). Default: nfld's native build, and the
#     system's linker when that build is missing or stale and for what nfld does not do (scripts/nfcxx-default-ld.rb).
#   --cache=DIR (NFCXX_CACHE=DIR): keeps each -c compile in DIR and takes it back when nothing it depends on changed (docs/notes/cxx-driver.md).
#                  For a .cu file it keeps the device images (DIR/cu-device): an unchanged device unit skips the device
#                  front end, the PTX emitter and ptxas; the rewriter and the host compile still run.
#   --patch-state=DIR (NFCXX_PATCH_STATE=DIR): experimental, unoptimized objects: a -c compile after an edit recompiles only the changed
#                  functions (docs/notes/pathb-function-patch.md). Not with the compile cache, which it replaces.
#   --cache-log=FILE (NFCXX_CACHE_LOG=FILE): with --cache, appends each lookup's key inputs, its key, and hit or miss to FILE, to diff a miss against a hit.
#   NFCXX_CACHE_REMOTE=gha: with the cache, objects are also kept in the GitHub Actions cache (scripts/nfcxx-cache-gha.rb), like sccache's GHA backend.
#   -fsanitize=address: AddressSanitizer (heap/stack/global overflow, use-after-free, double free, leaks). Path B (the default
#                  backend) calls libasan's checks before each access through a computed address (docs/notes/asan-plan.md), and
#                  a program Path B does not build falls back to gcc, which instruments the code; --backend=gcc is used.
#                  docs/notes/asan.md. -fno-sanitize=address undoes it; other -fsanitize= values are
#                  refused (-fsanitize=undefined and its checks are the UBSan option above).
#   -fsafe-pointers: Fil-C-style memory safety checks (docs/notes/safe-pointers.md). Implies Path B: pointer arithmetic must
#                  stay in its object, loads and stores must be in a live object (heap, global, escaping local), and a
#                  freed or returned-from object cannot be used; a failure prints "file:line: safety error: ..." and
#                  aborts. -fno-safe-pointers turns it off.
#   -flto (NFCXX_LTO=1): link-time optimization on Path B. A compile stores the unit's IR in its object (which stays a complete
#                  object), and a link with -flto compiles the objects that carry IR again as one module, so functions are
#                  inlined across translation units. -fno-lto undoes it. x86-64 and arm64 Linux, arm64 macOS. On the gcc backend it is gcc's -flto.
#                  -fno-fat-lto-objects (NFCXX_LTO_SLIM=1): the object is the IR alone, about a tenth of the compile's
#                  time, and only a link with -flto can use it. docs/notes/pathb-lto.md, tests/lto/run.sh.
#                  Device code of .cu files, on both back ends: kernels can call __device__ functions of other files
#                  (docs/notes/cuda-lto.md).
#   -ffile-prefix-map=OLD=NEW, -fmacro-prefix-map=, -fdebug-prefix-map=: the file names in the program and its debug information;
#                  SOURCE_DATE_EPOCH: __DATE__ and __TIME__ (docs/notes/reproducible.md).
#   -fborrowck: the local borrow checker beside each Path B compile (docs/notes/pathb-borrowck.md, "Driver"): a lifetime
#                  error fails the build with its diagnostic; a construct the checker refuses is a note. A command that names a
#                  C++ source and says nothing about it gets -fborrowck=warn; -fno-borrowck or NFCXX_BORROWCK=0 turn it off.
#                  -fborrowck-init also reports a local that some path to a read leaves uninitialized
#                  (-fborrowck: only one that every path does). -fborrowck=warn prints the errors as warnings and
#                  builds, without the notes. With --cache a unit is checked when it is compiled, not
#                  again when its object is taken back. A function marked
#                  [[nfcxx::unchecked]] is skipped and named on stderr. tests/borrowck/run.sh.
#   --freestanding: headers come only from lib/ (no EDG std headers, no hosted libc++/libstdc++),
#                  and --gnu-version defaults to 130000. Opt-in; see docs/notes/freestanding.md.
#   --target=NAME: with --freestanding and --emit-c only. The front end lays out the program for an EDG target (sizes,
#                  predefined macros) instead of the build host: linux_aarch64, linux_armv7, linux_riscv64, linux_riscv32,
#                  linux_i686, linux_k1om (Intel Knights Corner: freestanding, the k1om GCC; docs/notes/k1om.md), win64 (MinGW's macros when MinGW is installed at setup; docs/notes/freestanding.md, "Windows"), win32. The generated C is for that target, so the
#                  host cc must not compile it: give it to a cross compiler. docs/notes/freestanding.md, "Targets".
#   --cosmo: build with cosmocc (Cosmopolitan libc, APE output) as the C compiler. Implies --backend=gcc. cosmocc is
#                  read from NFCXX_COSMOCC, else build/cosmocc/bin/cosmocc (scripts/setup-cosmo.sh). docs/notes/cosmo.md.

# The driver starts about 30 Ruby helpers per compile, and each one loads RubyGems first: about 30 ms of its 40 ms startup.
# The helpers use the standard library only, so the driver's children run with --disable=gems (the same outputs; a hello-world
# compile drops from about 2.1 s to 1.0 s). Set before the first child starts; the driver itself is already running.
# Under `bundle exec` RUBYOPT also holds Bundler's -r.../bundler/setup, which loads RubyGems and resolves the Gemfile in every
# helper all the same (a hello-world compile took 5.6 s under `bundle exec` against 0.6 s without it), so it is dropped for the
# children too. A helper that needs the bundle's gems requires bundler/setup itself (scripts/mrbbc-run.rb).
# The children also load scripts/nfcxx-iseq-cache.rb first (RUBYOPT -r, as the driver requires it below), so they load the
# compiled forms of the files they require instead of parsing them again; not for a checkout whose path has a space in it,
# which RUBYOPT cannot carry.
# They read text as UTF-8 (NfcxxIseqCacheOpt.encoding), whatever the locale: the IR has the identifiers of the program.
# -fborrowck / -fno-borrowck: the local borrow checker on each Path B compile (docs/notes/pathb-borrowck.md, pathb-cc.rb).
# The driver takes the flag here, so no route has to know it, and exports it as NFCXX_BORROWCK for pathb-cc.rb, which checks. The
# compile cache's key holds both variables and every file of scripts/, the checker's among them, and only a build that succeeds is
# kept: an object it gives back was checked by the same checker.
# -fborrowck=warn (NFCXX_BORROWCK=warn): a lifetime error is a warning, and the notes of what was not checked are left out.
# -fborrowck-init is -fborrowck with the strict rule for uninitialized locals (NFCXX_BORROWCK_INIT).
borrowck_flags = %w[-fborrowck -fborrowck=warn -fborrowck-init -fno-borrowck]
borrowck = ARGV.reverse.find { |a| borrowck_flags.include?(a) }
ARGV.reject! { |a| borrowck_flags.include?(a) }
if borrowck
  ENV["NFCXX_BORROWCK"] = { "-fno-borrowck" => "0", "-fborrowck=warn" => "warn" }.fetch(borrowck, "1")
  ENV["NFCXX_BORROWCK_INIT"] = borrowck == "-fborrowck-init" ? "1" : nil
elsif ENV["NFCXX_BORROWCK"].to_s.empty? && ARGV.any? { |a| a.end_with?(".cpp", ".cc", ".cxx", ".C") }
  ENV["NFCXX_BORROWCK"] = "warn"   # C++ sources are checked unless the command says otherwise; C is not
end
# The checker keeps its results beside the compile cache's objects (scripts/pathb-cc.rb, borrowck_cache): --cache=DIR is told here.
if %w[1 warn].include?(ENV["NFCXX_BORROWCK"]) && ENV["NFCXX_BORROWCK_CACHE"].to_s.empty?
  given = ARGV.reverse.find { |a| a.start_with?("--cache=") }.to_s.delete_prefix("--cache=")
  ENV["NFCXX_BORROWCK_CACHE"] = File.join(File.absolute_path(given), "borrowck") unless given.empty?
end
# -flto[=N|auto|jobserver|thin|full] / -fno-lto (the last wins): link-time optimization on Path B (docs/notes/pathb-lto.md).
# Exported as NFCXX_LTO for scripts/pathb-cc.rb (a compile stores the unit's IR in its object) and for the Path B link, which
# merges the objects that carry IR (scripts/pathb-lto.rb). The option stays on the command line: the routes accept it, and it
# is part of the compile cache's key. On the gcc backend scripts/gcc-cc.rb reads the variable (gcc's own -flto).
lto_flag = ARGV.reverse.find { |a| a == "-flto" || a.start_with?("-flto=") || a == "-fno-lto" }
ENV["NFCXX_LTO"] = lto_flag == "-fno-lto" ? "0" : "1" if lto_flag
# -flto=thin: the units are compiled each by itself with imports, not merged (NFCXX_LTO_MODE, scripts/pathb-lto.rb)
ENV["NFCXX_LTO_MODE"] = lto_flag == "-flto=thin" ? "thin" : "full" if lto_flag && lto_flag != "-fno-lto"
# -fno-fat-lto-objects / -ffat-lto-objects (the last wins): with -flto on Path B, a compile writes a slim object, the unit's IR
# and symbols and no code (NFCXX_LTO_SLIM for scripts/pathb-cc.rb), and the link compiles it.
slim_flag = ARGV.reverse.find { |a| a == "-fno-fat-lto-objects" || a == "-ffat-lto-objects" }
ENV["NFCXX_LTO_SLIM"] = slim_flag == "-fno-fat-lto-objects" ? "1" : "0" if slim_flag
# -ffile-prefix-map=OLD=NEW and its macro and debug forms: NFCXX_PREFIX_MAP, for the front ends (be/nfcxx_repro.h), the assembler
# and gcc-cc.rb. They are taken off the command line here (the compile cache's key has the variable), but not for -E, which the
# host compiler does.
prefix_maps = ARGV.grep(/\A-f(?:file|macro|debug)-prefix-map=./)
unless prefix_maps.empty?
  ENV["NFCXX_PREFIX_MAP"] = [*ENV["NFCXX_PREFIX_MAP"].to_s.split("\n"), *prefix_maps].join("\n")   # the variable's first: the last match wins
  ARGV.reject! { |a| prefix_maps.include?(a) } unless ARGV.include?("-E")
end
# --patch-state=DIR (NFCXX_PATCH_STATE): a Path B -c compile keeps its state in DIR and, after an edit, compiles only the
# functions that changed (scripts/pathb-fpatch.rb, docs/notes/pathb-function-patch.md). Taken off the command line here.
patch_flag = ARGV.reverse.find { |a| a.start_with?("--patch-state=") }
ENV["NFCXX_PATCH_STATE"] = patch_flag.delete_prefix("--patch-state=") if patch_flag
ARGV.reject! { |a| a.start_with?("--patch-state=") }
ENV["NFCXX_PATCH_STATE"] = File.absolute_path(ENV["NFCXX_PATCH_STATE"]) unless ENV["NFCXX_PATCH_STATE"].to_s.empty?
proof_flag = ARGV.reverse.find { |a| a == "-fproof" || a == "-fno-proof" }
ARGV.reject! { |a| a == "-fproof" || a == "-fno-proof" }
if proof_flag
  ENV["NFCXX_PROOF"] = proof_flag == "-fproof" ? "1" : "0"
end
require_relative "nfcxx-iseq-cache"
ENV["RUBYOPT"] = [*ENV["RUBYOPT"].to_s.split.reject { |opt| opt.match?(%r{\A-r\S*bundler/setup\z}) || opt == NfcxxIseqCacheOpt::RUBYOPT },
                  "--disable=gems", *NfcxxIseqCacheOpt.encoding(ENV["RUBYOPT"]), *NfcxxIseqCacheOpt::RUBYOPT].join(" ")

require "rbconfig"
require_relative "nfcxx-mrbbc"
require_relative "nfcxx-host-probe"
require_relative "nfcxx-default-ld"
NfcxxDefaultLd.apply(ARGV, ENV)   # (before the probes: they are answers for this environment)
# (before the rest is loaded: the probes run while it is)
NfcxxHostProbe.start(NfcxxMrbbc.script_command("host-sys.rb", ENV["RUBY"] || RbConfig.ruby))
require "tempfile"
require "tmpdir"
require "fileutils"
require "open3"
require_relative "nfcxx-loop"
require_relative "nfcxx-setup-args"
require_relative "nfcxx-second-pass"
require_relative "nfcxx-cache-config"
require_relative "nfcxx-sycl"
require_relative "nfcxx-syntax-only"
require_relative "nfcxx-layout-dump"
require_relative "nfcxx-php"
require_relative "nfcxx-ocaml"
require_relative "nfcxx-mrbbc"
require_relative "nfcxx-query"
require_relative "nfcxx-pch"

root = File.expand_path("..", __dir__)
ROOT = root
oracle = File.join(root, "tests", "driver-body", "nfcxx-oracle.sh")
SYCL_SCRIPT = File.join(root, "scripts", "nfcxx-sycl.rb")

# -x c++-header (scripts/nfcxx-pch.rb): the header compiled as a source, and a stand-in for the .gch
if (header = NfcxxPch.plan(ARGV))
  exit NfcxxPch.run([RbConfig.ruby, __FILE__], header)
end

# A .php input (scripts/nfcxx-php.rb, docs/notes/php-pathb.md): the PHP front end and Path B build it, by scripts/php-build.sh.
# No other route takes a .php file, so this one runs before them all.
if (php_plan = NfcxxPhp.plan(ARGV))
  $stderr.write("nfcxx: driver: php\n") if ENV["NFCXX_DRIVER_TRACE"] == "1"
  exit NfcxxPhp.run(php_plan, ROOT)
end

# .ml inputs (scripts/nfcxx-ocaml.rb, docs/notes/ocaml-pathb.md): ocamlc, then the OCaml bytecode front end and Path B, by
# scripts/ocaml-build.sh. No other route takes a .ml file.
if (ocaml_plan = NfcxxOcaml.plan(ARGV))
  $stderr.write("nfcxx: driver: ocaml\n") if ENV["NFCXX_DRIVER_TRACE"] == "1"
  exit NfcxxOcaml.run(ocaml_plan, ROOT)
end

# .hs and .lhs inputs (scripts/nfcc-hs.rb, docs/notes/haskell.md): MicroHs translates the Main module's program to C, which
# takes the input's place, and a link gets MicroHs's runtime; every later step sees a .c input, as nfcc's do.
require_relative "nfcc-hs"
if NfccHs.wanted?(ARGV)
  hs_tmp = Dir.mktmpdir("nfcxx-hs")
  at_exit { FileUtils.rm_rf(hs_tmp) }
  begin
    ARGV.replace(NfccHs.rewrite(ARGV, hs_tmp))
  rescue NfccHs::Failed => e
    $stderr.puts e.message.sub(/\Anfcc:/, "nfcxx:") unless e.message.empty?
    exit e.status
  end
end

# The class layout dumps (-fdump-record-layouts, -fdump-vtable-layouts, -fdump-lang-class=, /d1reportAllClassLayout, ...; docs/notes/
# layout-dump.md) run first, on the C++ inputs, and their options are removed: the compile then goes on as if they were not given.
if (layout = NfcxxLayoutDump.plan(ARGV))
  layout_status = NfcxxLayoutDump.run(layout)
  exit layout_status unless layout_status.zero?
  ARGV.replace(NfcxxLayoutDump.strip(ARGV))
end

# -fsyntax-only (the type check) comes first, as it came first in the body: the command is rewritten (scripts/nfcxx-syntax-only.rb),
# and this driver runs again on the rewritten command in a temporary directory, with its status.
if (syntax = NfcxxSyntaxOnly.plan(ARGV))
  $stderr.write("nfcxx: driver: plan\n") if ENV["NFCXX_DRIVER_TRACE"] == "1"   # the route the pre-loop plan took
  status = nil
  Dir.mktmpdir("nfcxx-fso.") do |dir|
    system(RbConfig.ruby, __FILE__, *NfcxxSyntaxOnly.args_in(syntax, dir))
    status = $?.exitstatus || 128 + $?.termsig
  end
  exit status
end

# --bundle-libs and --cuda-driver= (docs/notes/bundle.md, docs/notes/cuda-driver.md): the wrappers (scripts/wrap.rb) come after the
# -fsyntax-only step and before anything else, as they came first in the body. Status 254 from the bundle wrapper means nothing
# was done and the run goes on; any other status ends the run. A --cuda-driver= run goes on with the arguments the wrapper gives
# (the --cuda-driver= options left out), or is run again with the shim in place of libcuda (EXEC) and ends with that status.
WRAP_RB = File.join(root, "scripts", "wrap.rb")
DRIVER_SHIM = File.join(root, "nfcxx")
WRAP_GO_ON = 254
# Most commands have none of what the wrappers act on, and the wrapper's answer for them is known without starting it (a Ruby
# process each): the bundle wrapper goes on (254) unless an argument has " --bundle-" (scripts/driver-loop.rb bundle_wrap's
# first test), and the CUDA wrapper prints CONTINUE and the arguments as they are when no argument is --cuda-driver= or a
# libcuda (cuda_driver_wrap's cuda_libcuda?), NFCXX_CUDA_DRIVER is empty or valid, and no argument has a line break (which
# its lines could not carry, or would lose).
$stderr.write("nfcxx: driver: plan\n") if ENV["NFCXX_DRIVER_TRACE"] == "1" && ARGV.any? { |a| a.start_with?("--bundle-") }
if (" " + ARGV.join(" ") + " ").include?(" --bundle-")
  system(RbConfig.ruby, WRAP_RB, "bundle", DRIVER_SHIM, *ARGV)
  bundle_status = $?.exitstatus || 128 + $?.termsig
  exit bundle_status unless bundle_status == WRAP_GO_ON
end
cuda_untouched = ["", "auto", "cudart", "libcuda"].include?(ENV["NFCXX_CUDA_DRIVER"].to_s) && ARGV.none? do |a|
  a.include?("\n") || a.include?("\r") || a.start_with?("--cuda-driver=") ||
    %w[-lcuda -l:libcuda.so -l:libcuda.so.1].include?(a) || a.end_with?("/libcuda.so") || a.end_with?("/libcuda.so.1")
end
if cuda_untouched
  cuda_lines = ["CONTINUE", *ARGV]
else
  cuda_out = IO.popen([RbConfig.ruby, WRAP_RB, "cuda-driver", DRIVER_SHIM, *ARGV], &:read)
  cuda_status = $?.exitstatus || 128 + $?.termsig
  exit cuda_status unless cuda_status == 0
  cuda_lines = cuda_out.lines.map(&:chomp)
end
cuda_kind = cuda_lines.shift
if cuda_kind == "EXEC"
  system({ "NFCXX_CUDA_DRIVER" => "libcuda" }, DRIVER_SHIM, *cuda_lines)
  exit($?.exitstatus || 128 + $?.termsig)
end
ARGV.replace(cuda_lines)

# The route dispatch: the pre-loop plan (scripts/nfcxx-loop.rb) runs in scripts/nfcxx-run.rb, and a gcc-route refusal
# (scripts/nfcxx-gcc-plan.rb --live, status 2) is printed here, as the bash prints it. Every other argument list goes to the
# oracle below, which runs the gcc and Path B plans itself (its routes call nfcxx_plan_run and the --records planner).
LOOP = File.join(ROOT, "scripts", "nfcxx-loop.rb")
GCC_PLAN = File.join(ROOT, "scripts", "nfcxx-gcc-plan.rb")
PATHB_PLAN = File.join(ROOT, "scripts", "nfcxx-pathb.rb")
CUDA_LIVE = File.join(ROOT, "scripts", "nfcxx-cuda-live.rb")
RUNNER = File.join(ROOT, "scripts", "nfcxx-run.rb")
# The two planners and the runner of a Path B plan run as their compiled helpers (scripts/nfcxx-mrbbc.rb) when those are built
# and fresh, else under this Ruby: the same arguments, output and status (NfcxxMrbbc.script_command; NFCXX_GCC_PLAN_BACKEND,
# NFCXX_PATHB_PLAN_BACKEND and NFCXX_RUN_BACKEND=ruby keep the Ruby). A Path B plan's compiles (RUN ROOT/scripts/pathb-cc.rb)
# run the compiled pathb-cc the same way (pathb_plan_text).
def helper_cmd(script) = NfcxxMrbbc.script_command(script, RbConfig.ruby)
PLAN_KINDS = %w[RUN EXEC CP CAT LN ENV].freeze
# the kinds of a Path B plan (scripts/nfcxx-pathb.rb --tabs --checks --live): its compiles and links, the CHECK after each
# pathb-cc, and the trace and time log lines
PATHB_KINDS = %w[RUN EXEC CP TRACE TIMELOG START SPAN SPANF CHECK].freeze

def plan_text?(out)
  first = out.lines.first
  !first.nil? && PLAN_KINDS.include?(first.split(/[ \t]/, 2).first)
end

def pathb_text?(out)
  first = out.lines.first
  !first.nil? && PATHB_KINDS.include?(first.split(/[ \t]/, 2).first)
end

# a refusal the bash makes before it runs anything (the Path B port's sanitizer refusals): the message, printed by the driver
Refusal = Struct.new(:message)

# the loop's plan mode (`ruby scripts/nfcxx-loop.rb ARG...`), run in this process (loop_main_captured: the same output and status)
def planned_loop?(args)
  out, _err, status = loop_main_captured(args)
  status == 0 && plan_text?(out)
end

# the refusals before the oracle, [input, setup] (scripts/nfcxx-setup-args.rb refusals), computed when one is needed: the
# input's (CUDA, .cpp2 and module) come after the gcc planner in the bash, the setup's after them
def driver_refusals
  @driver_refusals ||= NfcxxSetupArgs.refusals(ARGV, ENV)
end

def gcc_plan(args)
  out, err, status = Open3.capture3(*helper_cmd("nfcxx-gcc-plan.rb"), "--tabs", "--live=#{ROOT}", *args)
  # a refusal (status 2): the port's message is the bash's, so the driver prints it and stops here, as the bash would
  # the setup's refusals come first, as the bash checks them before the backend's name (the setup check below prints them)
  if status.exitstatus == 2 && !plan_text?(out) && driver_refusals[1].nil?
    trace_route("gcc-plan")
    $stderr.write(err)
    exit(2)
  end
  nil
end

# The Path B plan of these arguments (scripts/nfcxx-pathb.rb --live --checks): the default backend, or --backend=pathb (the
# bash's two choices for a hosted compile or link; a gcc choice is the gcc plan's). Returns the plan text, a Refusal (the
# port's refusal, which the bash makes before it runs anything), or nil when the port does not plan these arguments. The
# compile cache (--cache, --cache-log) is the bash's own lookup and store, which the port does not plan: those go to the bash.
# the CUDA compile of these arguments (a .cu input): its status, or nil when the port does not plan them (exit 3 from it).
# It runs the compile itself, in stages, so this is not a probe. Its exit 3 means the bash runs the arguments: when that
# comes after its stages ran, the stages' output is dropped and the bash's own output is the one printed (the bash rewrites
# the same files).
def cuda_run(args)
  return nil unless args.any? { |a| a.end_with?(".cu") }

  pid = Process.spawn(RbConfig.ruby, CUDA_LIVE, "--", *args)
  Process.wait(pid)
  status = $?.exitstatus || 128 + $?.termsig
  status == 3 ? nil : status
end

def pathb_plan(args)
  return nil if ENV.key?("NFCXX_BACKEND") || args.any? { |a| a.start_with?("--cache") }

  backends = args.select { |a| a.start_with?("--backend=") }
  choice, rest =
    if backends.empty? then ["default", args]
    elsif backends == ["--backend=pathb"] then ["pathb", args - backends]
    else return nil
    end
  out, err, status = Open3.capture3(*helper_cmd("nfcxx-pathb.rb"), "--tabs", "--checks", "--live=#{ROOT}", "--backend=#{choice}",
                                    "--", *rest)
  return Refusal.new(err) if status.exitstatus == 2 && out.strip.empty? && !err.strip.empty?
  return nil unless status.success? && pathb_text?(out)

  err.each_line { |l| $stderr.write(l) if l.start_with?("nfcxx: warning: unknown option ") } # scripts/pathb-options.rb
  out
end

def trace_route(kind)
  $stderr.write("nfcxx: driver: #{kind}\n") if ENV["NFCXX_DRIVER_TRACE"] == "1"
end

# a Path B plan's compiles with the compiled pathb-cc when it is built and fresh (the plan names the script)
def pathb_plan_text(text)
  cmd = NfcxxMrbbc.script_command("pathb-cc.rb", RbConfig.ruby)
  return text unless cmd.size == 1

  text.gsub(%r{^RUN\tROOT/scripts/pathb-cc\.rb\t}) { "RUN\t#{cmd[0]}\t" }
end

# runs a plan text with the runner (scripts/nfcxx-run.rb --plan); returns its status
def run_plan_text(text)
  Dir.mktmpdir("nfcxx-plan") do |dir|
    file = File.join(dir, "plan.txt")
    File.write(file, text)
    pid = Process.spawn(*helper_cmd("nfcxx-run.rb"), "--root=#{ROOT}", "--plan=#{file}")
    Process.wait(pid)
    $?.exitstatus || 128 + $?.termsig
  end
end

# The SYCL kernel integration (docs/notes/sycl-kernel-builtins.md): a -c compile of one C++ source that includes the oneAPI SYCL
# headers (a -I directory holding sycl/detail/kernel_desc.hpp) runs in two passes, as the real toolchain's integration headers
# do. The decision and the two passes are scripts/nfcxx-sycl.rb's (tests/nfcxx-sycl/run.sh checks them against the bash block).
# The bash body ran this check after its early exits and before its setup, and the early exits never refuse these arguments
# (they have one source, a compile, and no -E, -x or EDG-less path), so the check runs here, before the body, with the body's
# environment (the temporary root and the trace are set up below, and the passes inherit them as before).
def sycl_applies?
  NfcxxSycl.applies?(ARGV)
rescue StandardError
  false
end

# B5: the cache configuration's refusal (NFCXX_CACHE_REMOTE, scripts/nfcxx-cache-config.rb plan). The bash checks it first (its
# line 115, before the argument loop, the routes and the setup, and before its trace begins), so it is checked before anything
# else here. The bash's -fsyntax-only pre-loop plan runs before it, so that command is the oracle's.
unless ARGV.include?("-fsyntax-only")
  _cache_config, cache_refusal = NfcxxCacheConfig.plan(ENV, Process.euid)
  if cache_refusal
    $stderr.puts(cache_refusal)
    exit(2)
  end
end

case (query = NfcxxQuery.plan(ARGV))
when String
  $stdout.write(query)
  exit
when Array
  exec(*query)
end

if planned_loop?(ARGV)
  trace_route("plan")
  pid = Process.spawn(RbConfig.ruby, RUNNER, "--root=#{ROOT}", "--", *ARGV)
  Process.wait(pid)
  exit($?.exitstatus || 128 + $?.termsig)
end

# the gcc plan's kinds (CD, NOTE, CHECK, STORE, the placeholders) are the bash's nfcxx_plan_run's: a gcc plan is left to the oracle
# below (only its refusal is printed here). The Path B plan is run below, with the runner, which takes its kinds.
gcc_plan(ARGV) # a refusal exits here; a plan is left to the oracle

# the Path B plan (the default backend, or --backend=pathb), run by the runner: the CHECK lines of the plan are the bash's rule for
# a pathb-cc status (the gcc form re-executes the driver with NFCXX_BACKEND=gcc, as the bash does), so a failed compile is not
# run a second time here. The setup's and the input's refusals come first, as the bash prints them (the oracle prints them).
unless driver_refusals.any?
  cu = cuda_run(ARGV)
  if cu
    trace_route("cuda-plan")
    exit(cu)
  end
  pb = pathb_plan(ARGV)
  if pb.is_a?(Refusal)
    trace_route("pathb-plan")
    $stderr.write(pb.message)
    exit(2)
  end
  if pb
    trace_route("pathb-plan")
    exit(run_plan_text(pathb_plan_text(pb)))
  end
end
trace_route("bash")

# The driver body (scripts/nfcxx-body.rb) runs in this process: the same arguments and environment, the trace, the temporary
# directories (a root this process owns, removed when the run ends unless the intermediates are kept), and the SYCL build and the
# refusals before it, as the driver has them above. A fallback to the gcc backend runs the body again with NFCXX_BACKEND=gcc.
require_relative "nfcxx-body"

keep = ENV["NFCXX_KEEP_INTERMEDIATES"] == "1" || ARGV.include?("--keep-intermediates")
# Only the first SIGTERM or SIGHUP raises. `timeout` sends one to its child and another to the process group, and the second
# must not cut the removal below short; nor may one that arrives while the root is being made leave it behind.
caught = nil
armed = false
%w[TERM HUP].each do |name|
  before = trap(name) do
    next if caught
    caught = name
    raise SignalException, name if armed
  end
  trap(name, before) if before == "IGNORE" # under nohup, say
end
tmproot = Dir.mktmpdir("nfcxx-tmp.")
status_code = 1
begin
  armed = true
  raise SignalException, caught if caught
  ENV["NFCXX_TMP_OWNED"] = "1"
  ENV["TMPDIR"] = tmproot
  input, setup = driver_refusals
  sycl = sycl_applies?
  refusal = sycl ? nil : (input || setup)
  if sycl
    system(ENV.to_h, ENV["RUBY"] || RbConfig.ruby, SYCL_SCRIPT, "run", "--root=#{ROOT}", *ARGV)
    status_code = $?.exitstatus || 128 + $?.termsig
  elsif refusal
    status_code = NfcxxBody.refuse(ARGV, ENV, refusal.message.end_with?("\n") ? refusal.message : "#{refusal.message}\n", refusal.status)
  else
    begin
      status_code = NfcxxBody.run(ARGV, ENV)
    rescue NfcxxBody::Fallback => e
      $stderr.puts(e.message)
      trace_route("gcc-fallback")
      ENV["NFCXX_BACKEND"] = "gcc"
      status_code = NfcxxBody.run(PathbOptions::FALLBACK + ARGV, ENV)
    end
  end
ensure
  begin
    armed = false
  ensure
    FileUtils.rm_rf(tmproot) unless keep
  end
end
exit status_code
