#!/usr/bin/env ruby
# nfcxx's argument loop, ported from the bash in nfcxx (the "while [ $# -gt 0 ]" loop after its setup). The first slice
# covers the loop itself with the default environment (no NFCXX_* variables): the options set the state below, and an
# error exits 2 with nfcxx's message. Checked against the bash by tests/nfcxx/loop-state.sh, which runs nfcxx's own setup
# and loop with the build step (ensure_tool) stubbed out (tests/nfcxx/option-state.sh).
#
# -fsyntax-only (the re-run before the setup) prints the command the bash would run instead of the state (syntax_only_plan).
# --bundle-* (the re-run before the setup) prints the commands it runs (bundle_plan). --cuda-driver= and a link that names
# libcuda (the wrap of scripts/wrap.rb, after the bundle re-run) prints the driver's re-run, or a note or an
# error, or goes on without --cuda-driver= (cuda_driver_step). Not covered in this slice (refused as "unported", exit 3):
# -fuse-ld= (which asks the shell whether ld.NAME exists; the port takes that as --ld-available=), and the NFCXX_*
# variables that are not in the apply_environment list.
#
#   ruby scripts/nfcxx-loop.rb ARG...   prints the state the loop leaves, one line per variable
#   ruby scripts/nfcxx-loop.rb --records --ld-available=... -- ARG...
#                                       the loop alone, as NUL-terminated records (records mode, see run_records): what the
#                                       driver reads after its setup (nfcxx's loop is a consumer of these records)
#   --ld-available=NAME,...             the ld.NAME programs that exist (for -fuse-ld=NAME)
#   --nfcxx-env=NAME=VALUE              the environment (NFCXX_CUDA_DRIVER, CUDA_HOME, and the NFCXX_* state variables)
#   --nfcxx-machine=M                   uname -m (default x86_64)
#   --nfcxx-cuda-file=PATH              PATH is an existing file (repeated; the headers the wrap tests)
#   --nfcxx-cuda-dir=PATH               PATH is an existing directory (repeated; $home/lib64)
#   --nfcxx-cuda-rtv=PATH=N             CUDART_VERSION of the header at PATH (absent when the file has no such line)
#   --nfcxx-shim=ok|error:TEXT          the shim's result: ok (the archive path is ROOT/build/cuda-driver/SHIM/libnfcxx_cudrv.a,
#                                       a stand-in for the hashed path), or it did not build, with the text it printed
#   The facts are the files the bash tests: tests/nfcxx/loop-state.sh gives the port the real ones for the toolkits it uses.

require "shellwords"
require_relative "pathb-options"

class NfcxxUnported < StandardError
end

class NfcxxExit < StandardError
  attr_reader :status
  def initialize(message, status)
    super(message)
    @status = status
  end
end

# a value option (-o, -x, -MF, -MT, -MQ, -include, -isystem) given last: the bash reads $2 unset (set -u) and ends the driver
class NfcxxMissing < StandardError
end

# The scalar state of the loop (the bash globals of the same names), in the order the text output prints them.
LOOP_SCALARS = %i[std out outset emit_c emit_hip backend backend_explicit path_b ir_opt ir_opt_set eh_unwind_on eh_shim_on optlvl
                  cache_dir cache_log_file keep_intermediates time_log instantiate promote_slots unroll struct_slots pathb_c
                  ld_name obfuscate dialect dialect_asked gnu gnu_user freestanding cosmo target trace moddir asan safeptr
                  sanitize shared pic rdynamic compile_only asm pthread preprocess xlang stdin_src depmode dfile dtarget depphony
                  ncpp nobj system_paths vec_assoc].freeze
# the array state of the loop, in the order the text output prints them
# the options of -E that shape its output (-dM: the macros, which Meson asks for)
PREPROCESSOR_FLAGS = %w[-P -C -CC -dM -dD -dN -dI -dU -v].freeze
LOOP_ARRAYS = %i[files cflags cfiles cu_inputs cpp2_inputs srcs ppflags pie_opts preinc sysdirs isa diag_opts asanopts].freeze

# The state of the loop (the bash globals of the same names). A scalar records each assignment the loop makes (assigned):
# the driver's records mode sets only those, and keeps the value its own setup gave the others.
class LoopState
  LOOP_SCALARS.each do |name|
    define_method(name) { instance_variable_get("@#{name}") }
    define_method("#{name}=") do |value|
      @assigned << name unless @assigned.include?(name)
      instance_variable_set("@#{name}", value)
    end
  end
  attr_reader :assigned
  attr_reader(*LOOP_ARRAYS)

  def initialize
    @std = "--c++23"
    @out = "a.out"
    @outset = 0
    @emit_c = 0
    @emit_hip = ""
    @backend = ""
    @backend_explicit = 0
    @path_b = 0
    @ir_opt = ""
    @ir_opt_set = 0
    @eh_unwind_on = 0
    @eh_shim_on = 1
    @optlvl = "-O2" # the gcc backend's C compile level (nfcxx-eccp-plan.rb, body's c_inputs); -O* sets it, last wins
    @cache_dir = ""
    @cache_log_file = ""
    @keep_intermediates = 0
    @time_log = ""
    @instantiate = "used"
    @promote_slots = 1
    @unroll = 1
    @struct_slots = 1
    @pathb_c = ""
    @ld_name = ""
    @obfuscate = 0
    @dialect = "g++"
    @dialect_asked = ""
    @gnu = ""
    @gnu_user = ""
    @freestanding = 0
    @cosmo = 0
    @target = ""
    @trace = ""
    @moddir = ""
    @asan = 0
    @safeptr = 0
    @sanitize = ""
    @shared = 0
    @pic = 0
    @rdynamic = 0
    @compile_only = 0
    @asm = 0
    @pthread = 0
    @preprocess = 0
    @xlang = ""
    @stdin_src = 0
    @depmode = ""
    @dfile = ""
    @dtarget = ""
    @depphony = ""
    @ncpp = 0
    @nobj = 0
    @system_paths = ""
    @files = []
    @cflags = []
    @cfiles = []
    @cu_inputs = []
    @cpp2_inputs = []
    @srcs = []
    @ppflags = []
    @pie_opts = []
    @preinc = []
    @sysdirs = []
    @isa = []
    @diag_opts = []
    @asanopts = []
    @vec_pb = nil
    @assigned = []
  end

  attr_accessor :vec_pb
end

# The NFCXX_* variables that set the loop's state during nfcxx's setup, as the setup reads them: the port takes them as
# explicit inputs (--nfcxx-env=NAME=VALUE, one per variable that is set, empty values included) instead of reading the
# environment. A variable that is not in the list is not read here (the tools it names run after the loop).
ENV_STATE_VARIABLES = %w[NFCXX_BACKEND NFCXX_PATH NFCXX_IR_OPT NFCXX_EH_UNWIND NFCXX_EHSHIM NFCXX_CACHE NFCXX_CACHE_LOG
                         NFCXX_CACHE_REMOTE NFCXX_KEEP_INTERMEDIATES NFCXX_TIME_LOG NFCXX_INSTANTIATE NFCXX_PROMOTE_SLOTS
                         NFCXX_UNROLL NFCXX_STRUCT_SLOTS NFCXX_LD NFCXX_PATHB_C NFCXX_OBFUSCATE_KERNELS NFCXX_DIALECT
                         NFCXX_TRACE].freeze

# The NFCXX_* variables of the options that the bash driver read before its loop (nfcxx's defaults, which a flag overrides). Each
# one is assigned whether or not it is set, so the statements of --shell give the driver every one of them.
def apply_option_environment(state, env)
  state.ir_opt_set = env.key?("NFCXX_IR_OPT") ? 1 : 0
  state.ir_opt = env.fetch("NFCXX_IR_OPT", "")
  state.eh_unwind_on = env["NFCXX_EH_UNWIND"] == "1" ? 1 : 0
  state.eh_shim_on = env["NFCXX_EHSHIM"] == "0" ? 0 : 1
  state.keep_intermediates = env["NFCXX_KEEP_INTERMEDIATES"] == "1" ? 1 : 0
  state.time_log = env.fetch("NFCXX_TIME_LOG", "")
  state.instantiate = env.fetch("NFCXX_INSTANTIATE", "") == "" ? "used" : env["NFCXX_INSTANTIATE"]
  state.promote_slots = env.fetch("NFCXX_PROMOTE_SLOTS", "") == "" ? "1" : env["NFCXX_PROMOTE_SLOTS"]
  state.unroll = env.fetch("NFCXX_UNROLL", "") == "" ? "1" : env["NFCXX_UNROLL"]
  state.struct_slots = env.fetch("NFCXX_STRUCT_SLOTS", "") == "" ? "1" : env["NFCXX_STRUCT_SLOTS"]
  state.ld_name = env.fetch("NFCXX_LD", "")
  state.pathb_c = env.fetch("NFCXX_PATHB_C", "")
  obf = env.fetch("NFCXX_OBFUSCATE_KERNELS", "0")
  state.obfuscate = obf == "0" || obf == "" ? 0 : 1
end

# nfcxx's setup, for the variables above: each sets the loop's state the way the bash does (${VAR:-default}, and the
# tests of the value). env maps a variable name to its value (only the variables that are set); uid is id -u, and it is
# used only for the default remote-cache directory. The options of apply_option_environment come first.
def apply_environment(state, env, uid, tmpdir)
  apply_option_environment(state, env)
  state.backend = env["NFCXX_BACKEND"] if env.key?("NFCXX_BACKEND")
  state.path_b = 1 if env["NFCXX_PATH"] == "b"
  state.cache_dir = env["NFCXX_CACHE"] if env.key?("NFCXX_CACHE")
  state.cache_log_file = env["NFCXX_CACHE_LOG"] if env.key?("NFCXX_CACHE_LOG")
  remote = env.fetch("NFCXX_CACHE_REMOTE", "")
  unless remote.empty? || remote == "gha"
    raise NfcxxExit.new("nfcxx: NFCXX_CACHE_REMOTE takes gha (got '#{remote}')", 2)
  end
  if state.cache_dir.empty? && !remote.empty?
    base = tmpdir.empty? ? "/tmp" : tmpdir
    state.cache_dir = "#{base}/nfcxx-cache-#{uid}"
  end
  if env.key?("NFCXX_DIALECT")
    unless env["NFCXX_DIALECT"].empty?
      state.dialect = env["NFCXX_DIALECT"]
      state.dialect_asked = "1"
    end
  end
  state.trace = env["NFCXX_TRACE"] if env.key?("NFCXX_TRACE")
  apply_system_paths(state, env)
end

# nfcxx's setup exports NFCXX_SYSTEM_PATHS (the directories the rewriter treats as system directories): CUDA_HOME is put
# first when set, and with NFCXX_CUDA_TARGET=amdgpu lib/hip and ROCm's include directory go before it. ROOT stands for the
# repository. The result is the variable the tools after the loop read.
def apply_system_paths(state, env)
  sys = env.fetch("NFCXX_SYSTEM_PATHS", "")
  cuda = env.fetch("CUDA_HOME", "")
  sys = cuda + (sys.empty? ? "" : ":#{sys}") unless cuda.empty?
  target = env.fetch("NFCXX_CUDA_TARGET", "")
  target = "nvidia" if target.empty?
  if target == "amdgpu"
    rocm = env.fetch("ROCM", "")
    rocm = "/opt/rocm" if rocm.empty?
    sys = "ROOT/lib/hip:#{rocm}/include" + (sys.empty? ? "" : ":#{sys}")
  end
  sys = "ROOT/lib/vulkan" + (sys.empty? ? "" : ":#{sys}") if %w[vulkan metal cpu hexagon].include?(target)
  state.system_paths = sys
end

def onoff(flag, value)
  return 1 if value == "on" || value == "1"
  return 0 if value == "off" || value == "0"

  raise NfcxxExit.new("nfcxx: #{flag} takes on or off (got '#{value}')", 2)
end

def starts_with?(text, prefix)
  text.start_with?(prefix)
end

# the value of the option at args[i] (the next argument); the bash reads $2, which is unset when the option is last
def value_at(args, i, option)
  raise NfcxxMissing, option unless i + 1 < args.length

  args[i + 1].to_s
end

# The loop. args are the arguments after the setup's own set -- (no wrapper has changed them).
def run_loop(args, state, ld_available)
  i = 0
  n = args.length
  while i < n
    a = args[i]
    if a == "--emit-c" then state.emit_c = 1
    elsif a == "--emit-hip" then state.emit_hip = 1
    elsif starts_with?(a, "--backend=")
      state.backend = a[10..]
      state.backend_explicit = 1
      state.path_b = 1 if state.backend == "pathb"
    elsif starts_with?(a, "--ir-opt=")
      state.ir_opt = a[9..]
      state.ir_opt_set = 1
    elsif a == "--eh-unwind" then state.eh_unwind_on = 1
    elsif a == "--no-eh-unwind" then state.eh_unwind_on = 0
    elsif a == "--no-eh-shim" then state.eh_shim_on = 0
    elsif starts_with?(a, "--cache-log=") then state.cache_log_file = a[12..]
    elsif starts_with?(a, "--cache=") then state.cache_dir = a[8..]
    elsif a == "--keep-intermediates" then state.keep_intermediates = 1
    elsif starts_with?(a, "--time-log=") then state.time_log = a[11..]
    elsif starts_with?(a, "--instantiate=") then state.instantiate = a[14..]
    elsif starts_with?(a, "--promote-slots=") then state.promote_slots = onoff("--promote-slots", a[16..])
    elsif starts_with?(a, "--unroll=") then state.unroll = onoff("--unroll", a[9..])
    elsif starts_with?(a, "--struct-slots=") then state.struct_slots = onoff("--struct-slots", a[15..])
    elsif starts_with?(a, "--pathb-c=") then state.pathb_c = a[10..]
    elsif starts_with?(a, "-fuse-ld=")
      name = a[9..]
      if ld_available.include?(name)
        state.ld_name = name
      else
        state.files << a
      end
    elsif a == "--obfuscate-kernels" then state.obfuscate = 1
    elsif a == "--profile-ir" || starts_with?(a, "--profile-ir=")
      # docs/notes/profile-ir.md: the counters are written into Path B's assembly (scripts/nfcxx-pathb.rb plans them); the
      # gcc backend, or a Path B build that fell back to it, has none to offer
      raise NfcxxExit.new("nfcxx: --profile-ir needs the Path B backend (docs/notes/profile-ir.md)", 2)
    elsif a == "--profile"
      # docs/notes/profiler.md: the Path B route instruments the program (scripts/nfcxx-pathb.rb plans the hooks, the runtime
      # and the link); the gcc backend gets -finstrument-functions on the C compiles, with the profiler runtime linked in.
      # The backend is not forced here. The profile is written at run time when NFCXX_PROFILE names a file.
      state.cflags << "-finstrument-functions" unless state.cflags.include?("-finstrument-functions")
      state.rdynamic = 1 # the program's global functions go into the dynamic symbol table, so the profile can name them
      # The runtime is C: it goes in cfiles, compiled by gcc like any C input (body's c_inputs), so the C++ path (eccp,
      # EDG in C++ mode) never sees it, and c_inputs leaves -finstrument-functions off these files.
      prof_dir = File.expand_path("../lib/prof", __dir__)
      # allocation counts. A dynamic link: nfcxx_alloc.c defines malloc, calloc, realloc and free (forwarding to glibc's
      # __libc_*), and libc's PLT calls reach them. A static link cannot define them (libc.a's malloc.o would clash), so
      # nfcxx_alloc_wrap.c (nfcxx_alloc.c with the __wrap_ names) is linked with --wrap, which also covers libc.a's calls.
      static_link = args.include?("-static") || args.include?("-static-pie")
      alloc_src = static_link ? "nfcxx_alloc_wrap.c" : "nfcxx_alloc.c"
      [File.join(prof_dir, "nfcxx_prof.c"), File.join(prof_dir, "nfcxx_prof_cyg.c"),
       File.join(prof_dir, "nfcxx_machine.c"), File.join(prof_dir, alloc_src)].each do |src|
        state.cfiles << src unless state.cfiles.include?(src)
      end
      if static_link
        wrap = "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"
        state.files << wrap unless state.files.include?(wrap)
      end
    elsif a == "-fsanitize=address" then state.asan = 1
    elsif a == "-fsafe-pointers" then state.safeptr = 1
    elsif a == "-fno-safe-pointers" then state.safeptr = 0
    elsif a == "-fno-sanitize=address" then state.asan = 0
    elsif starts_with?(a, "-fsanitize-")
      raise NfcxxExit.new("nfcxx: #{a} is not supported (only -fsanitize=address; docs/notes/asan.md)", 2)
    elsif PathbOptions::FRAMES.include?(a) then state.asanopts << a
    elsif starts_with?(a, "--dialect=")
      state.dialect = a[10..]
      state.dialect_asked = 1
    elsif starts_with?(a, "--gnu-version=")
      state.gnu = a[14..]
      state.gnu_user = state.gnu
    elsif a == "--freestanding" then state.freestanding = 1
    elsif a == "--cosmo" then state.cosmo = 1
    elsif starts_with?(a, "--target=") then state.target = a[9..]
    elsif starts_with?(a, "--trace=") then state.trace = a[8..]
    elsif starts_with?(a, "--module-dir=") then state.moddir = a[13..]
    elsif a == "-shared"
      state.shared = 1
      state.pic = 1
    elsif a == "-fPIC" || a == "-fpic" then state.pic = 1
    elsif a == "-rdynamic" then state.rdynamic = 1
    elsif a == "-O" || %w[-O0 -O1 -O2 -O3 -O4 -Os -Og -Oz].include?(a)
      # the C compile level of the gcc backend (nfcxx-eccp-plan.rb, body's c_inputs) and of Path B (pathb-cc.rb, via pb_flags).
      # It stays in files too, as the bash loop left it, beside the optlvl scalar. -Ofast changes floating-point semantics,
      # so it is refused.
      state.optlvl = a == "-O" ? "-O1" : a
      state.files << a # as the bash loop left it
    elsif starts_with?(a, "-O")
      raise NfcxxExit.new("nfcxx: #{a} is not supported (only -O, -O0, -O1, -O2, -O3, -Os, -Og, -Oz)", 2)
    elsif a == "-c"
      state.compile_only = 1
      state.files << "-c"
    elsif a == "-S"
      # assembly only: a compile, whose output is .s (the body passes --asm to pathb-cc)
      state.compile_only = 1
      state.asm = 1
      state.files << "-S"
    elsif a == "-o"
      state.out = value_at(args, i, a)
      state.outset = 1
      i += 1
    elsif starts_with?(a, "-std=c++") then state.std = "--c++#{a[8..]}"
    elsif starts_with?(a, "-std=gnu++") then state.std = "--gnu++#{a[10..]}"
    elsif a == "-E" then state.preprocess = 1
    elsif PREPROCESSOR_FLAGS.include?(a) then state.ppflags << a
    elsif a == "-x"
      state.xlang = value_at(args, i, a)
      i += 1
    elsif a == "-" then state.stdin_src = 1
    elsif a == "-pthread"
      state.pthread = 1
      [state.cflags, state.files].each { |l| l << "-D_REENTRANT" } # as gcc (autoconf's AX_PTHREAD asks for it)
    # -fopenmp: the link gets libgomp (eccp rejects -fopenmp itself), as nfcxx does (PR #1230)
    elsif a == "-fopenmp" then state.files << "-lgomp"
    elsif a == "-fwrapv" || a == "-fno-strict-aliasing" then nil
    elsif starts_with?(a, "-fsanitize=")
      # the UBSan checks, comma-separated; the post-loop stage validates the names and takes Path B
      # address among the checks (-fsanitize=address,undefined) is AddressSanitizer beside the others
      names = a[11..].split(",", -1)
      state.asan = 1 if names.delete("address")
      value = names.join(",")
      state.sanitize = state.sanitize.empty? ? value : "#{state.sanitize},#{value}" unless value.empty?
    elsif a == "-fno-sanitize=all" then state.sanitize = ""
    elsif starts_with?(a, "-fno-sanitize=") || starts_with?(a, "-fsanitize-")
      raise NfcxxExit.new("nfcxx: #{a} is not supported (only -fsanitize=undefined and its checks, docs/notes/ubsan.md)", 2)
    elsif a == "-pipe" then nil
    elsif a == "-fvisibility-inlines-hidden" || starts_with?(a, "-fvisibility=") then nil
    elsif a == "-fPIE" || a == "-fpie"
      state.pie_opts << "--c_to_obj_option" << "-fPIE"
    elsif a == "-pie"
      state.pie_opts << "--c_to_obj_option" << "-pie"
    elsif a == "-flto" || starts_with?(a, "-flto=") || a == "-fno-lto" || a == "-ffat-lto-objects" || a == "-fno-fat-lto-objects"
      nil # link-time optimization: the driver exported it as NFCXX_LTO (scripts/nfcxx.rb), which scripts/gcc-cc.rb reads
    elsif a == "-ffunction-sections" || a == "-fdata-sections"
      # a section per function or object (CMake builds with --gc-sections): an option of the C compile of the gcc
      # backend, which eccp does not know (as nfcxx-gcc-plan.rb)
      state.pie_opts << "--c_to_obj_option" << a
    elsif starts_with?(a, "-Wl,") then state.files << a
    elsif starts_with?(a, "-l") && a.length > 2 then state.files << a
    elsif a == "-Wno-narrowing" then state.diag_opts << "--diag_warning=narrowing_conversion"
    # -freflection: C++26 static reflection (P2996, P3394 annotations) in EDG (docs/notes/reflection.md); GCC 16's spelling
    elsif a == "-freflection" then state.diag_opts << "--set_flag=reflection" unless state.diag_opts.include?("--set_flag=reflection")
    elsif a == "-fno-reflection" then state.diag_opts.delete("--set_flag=reflection")
    # -fno-rtti, -fno-exceptions, -fshort-enums, -fpack-struct, ...: EDG's own switches
    elsif PathbOptions.front_end(state.diag_opts, a) then nil
    elsif starts_with?(a, "-W") || a == "-w" then nil
    elsif a == "-ftree-vectorize" || a == "-fno-tree-vectorize"
      # the loop vectorizer of Path B (pathb-cc.rb --vectorize, --no-vectorize): not a file, dumped only when it is given
      state.vec_pb = a == "-ftree-vectorize" ? "--vectorize" : "--no-vectorize"
    elsif a == "-fassociative-math" || a == "-fno-associative-math"
      # the vectorizer may reassociate float sums (pathb-cc.rb --vectorize-assoc, qbe -F): off by default (the setup's flags)
      state.vec_assoc = a == "-fassociative-math" ? 1 : 0
    elsif starts_with?(a, "-m") then state.isa << a
    elsif a == "-MD" || a == "-MMD" then state.depmode = a
    elsif a == "-MP" then state.depphony = "-MP"
    elsif a == "-MF"
      state.dfile = value_at(args, i, a)
      i += 1
    elsif a == "-MT" || a == "-MQ"
      state.dtarget = value_at(args, i, a)
      i += 1
    elsif a == "-include"
      state.preinc << value_at(args, i, a)
      i += 1
    elsif a == "-isystem"
      state.sysdirs << value_at(args, i, a)
      i += 1
    elsif starts_with?(a, "-isystem") && a.length > 8 then state.sysdirs << a[8..]
    # -iquote DIR: a directory for "..." includes, searched here as -I (also for <...>); -idirafter DIR: after the -I
    # directories, as -isystem. Their argument is a directory, not an input file (as nfcxx-gcc-plan.rb).
    elsif a == "-iquote" || a == "-idirafter"
      dir = value_at(args, i, a)
      if a == "-iquote"
        state.cflags << "-I#{dir}"
        state.files << "-I#{dir}"
      else
        state.sysdirs << dir
      end
      i += 1
    elsif starts_with?(a, "-iquote") && a.length > 7
      state.cflags << "-I#{a[7..]}"
      state.files << "-I#{a[7..]}"
    elsif starts_with?(a, "-idirafter") && a.length > 10 then state.sysdirs << a[10..]
    elsif a.end_with?(".c") && !starts_with?(a, "-") then state.cfiles << a   # not -IDIR.c
    elsif (starts_with?(a, "-I") || starts_with?(a, "-D") || starts_with?(a, "-U")) && a.length > 2
      state.cflags << a
      state.files << a
    elsif a == "-I" || a == "-D" || a == "-U"
      raise NfcxxExit.new("nfcxx: #{a} needs an argument", 2) unless i + 1 < n

      state.cflags << "#{a}#{args[i + 1]}"
      state.files << "#{a}#{args[i + 1]}"
      i += 1
    elsif a.end_with?(".o")
      state.files << a
      state.nobj += 1
    elsif starts_with?(a, "-") || a.end_with?(".a") || a.match?(/\.so(?:\.[0-9]+)*\z/)
      state.files << a
    elsif a.end_with?(".cu")
      state.cu_inputs << a
      state.files << a
      state.ncpp += 1
      state.srcs << a
    elsif a.end_with?(".cpp2")
      state.cpp2_inputs << a
      state.files << a
      state.ncpp += 1
      state.srcs << a
    else
      state.files << a
      state.ncpp += 1
      state.srcs << a
    end
    i += 1
  end
  state
end

def emit(state)
  scalars = %w[std out outset emit_c emit_hip backend backend_explicit path_b ir_opt ir_opt_set eh_unwind_on eh_shim_on
               cache_dir cache_log_file keep_intermediates time_log instantiate promote_slots unroll struct_slots pathb_c
               ld_name obfuscate dialect dialect_asked gnu gnu_user freestanding cosmo target trace moddir asan safeptr
               sanitize shared pic rdynamic compile_only pthread preprocess xlang stdin_src depmode dfile dtarget depphony
               ncpp nobj system_paths]
  scalars.each { |name| $stdout.write("#{name}=#{state.public_send(name)}\n") }
  # -fassociative-math (only when it is given: the frozen bash body's state has no such line otherwise)
  $stdout.write("vec_assoc=1\n") if state.vec_assoc.to_s == "1"
  $stdout.write("asm=1\n") if state.asm.to_s == "1"
  $stdout.write("vec_pb=#{state.vec_pb}\n") if state.vec_pb
  %w[files cflags cfiles cu_inputs cpp2_inputs srcs ppflags pie_opts preinc sysdirs isa diag_opts asanopts].each do |name|
    state.public_send(name).each { |x| $stdout.write("#{name}+=#{x}\n") }
  end
end

# nfcxx's -fsyntax-only block, which runs before its setup: the compile again, without its object (a type check). Returns the
# command the bash runs as [kind, argv], kind RUN (the driver) or EXEC (nfcxx replaces itself), or nil when there is no
# -fsyntax-only. TMP stands for the temporary directory the bash makes for the object.
def syntax_only_plan(argv, tmp = "TMP")
  return nil unless argv.include?("-fsyntax-only")
  args = argv.reject { |b| b == "-fsyntax-only" }
  return ["EXEC", ["nfcxx", *args]] if args.include?("-E")
  if args.include?("-o")
    # an explicit -o is honoured by the real compile: the object goes to the temporary directory instead
    rewritten = []
    skip = false
    args.each do |b|
      if skip
        skip = false
        rewritten << "#{tmp}/x.o"
        next
      end
      skip = true if b == "-o"
      rewritten << b
    end
    return ["RUN", ["nfcxx", "-c", *rewritten]]
  end
  ["RUN", ["nfcxx", "-c", *args, "-o", "#{tmp}/x.o"]]
end

# nfcxx's --bundle-* options (scripts/wrap.rb, before its setup): the driver runs again on the arguments without them,
# and a link then goes through the bundler. Returns the commands the bash runs as [kind, argv] (RUN, EXEC), or nil when
# no --bundle- option is given. ROOT stands for the repository. The bundler's build (ninja) is taken to succeed.
BUNDLE_NO_LINK = %w[-c -E -S -M -MM -fsyntax-only --emit-c].freeze

# the list of a --bundle-*=a,b option: read splits on the commas, and the empty field after a last comma is dropped
def bundle_list(value)
  parts = value.split(",", -1)
  parts.pop if parts.last == ""
  parts
end

def bundle_plan(argv)
  return nil unless (" " + argv.join(" ") + " ").include?(" --bundle-")
  driver = "ROOT/nfcxx"
  on = false
  link = true
  out = "a.out"
  prev = nil
  opts = []
  args = []
  argv.each do |a|
    out = a if prev == "-o"
    opts.push("-L", a) if prev == "-L"
    if a == "--bundle-libs"
      on = true
    elsif a.start_with?("--bundle-exclude=", "--bundle-only=", "--bundle-add=")
      flag = if a.start_with?("--bundle-exclude=") then "--exclude"
             elsif a.start_with?("--bundle-add=") then "--add"
             else "--only"
             end
      bundle_list(a.split("=", 2)[1]).each { |x| opts.push(flag, x) }
    elsif a.start_with?("--bundle-stubs=") then opts.push("--stubs", a[15..])
    elsif a.start_with?("--bundle-runpath=") then opts.push("--runpath", a[17..])
    elsif a.start_with?("--bundle-rpath=") then opts.push("--rpath", a[15..])
    elsif a.start_with?("--bundle-")
      raise NfcxxExit.new("nfcxx: unknown option #{a} (--bundle-libs, --bundle-exclude=, --bundle-only=, --bundle-add=, --bundle-stubs=, --bundle-runpath=, --bundle-rpath=)", 2)
    else
      args << a
      link = false if BUNDLE_NO_LINK.include?(a)
      opts.push("-L", a[2..]) if a.start_with?("-L") && a.length > 2
    end
    prev = a
  end
  raise NfcxxExit.new("nfcxx: the --bundle-* options need --bundle-libs", 2) unless on
  plan = [["RUN", [driver, *args]]]
  return plan unless link
  plan << ["EXEC", ["ROOT/build/nfcbundle", *opts, out, "-o", out]]
  plan
end

# ============================================================================================================================
# --cuda-driver= (scripts/wrap.rb, cuda_driver_wrap; docs/notes/cuda-driver.md). The bash is sourced after the
# bundle re-run and before the setup, and it sees every argument: a link that names libcuda (-lcuda, -l:libcuda.so[.1], a
# path ending in libcuda.so[.1]) is run again through the shim and libcudart (EXEC), and otherwise the arguments go on
# without --cuda-driver=*. The toolkit's files and the machine are the facts the bash reads (CudaFacts, the options above).
# ============================================================================================================================

CUDA_LIBCUDA_PATTERNS = ["-lcuda", "-l:libcuda.so", "-l:libcuda.so.1", "*/libcuda.so", "*/libcuda.so.1"].freeze
CUDA_STATIC_PATTERNS = ["-lcudart_static", "*/libcudart_static.a"].freeze
CUDA_SHIM_ARCHIVE = "ROOT/build/cuda-driver/SHIM/libnfcxx_cudrv.a".freeze

# a bash case pattern: * matches a slash and a leading dot
def cuda_glob?(text, patterns)
  patterns.any? { |pattern| File.fnmatch(pattern, text, File::FNM_DOTMATCH) }
end

# The facts the bash reads from the machine and the filesystem. take(option) records one --nfcxx-* option of this section.
class CudaFacts
  attr_accessor :machine, :shim

  def initialize
    @machine = "x86_64"
    @shim = "ok"
    @files = []
    @dirs = []
    @rtv = {}
  end

  def file?(path)
    @files.include?(path)
  end

  def dir?(path)
    @dirs.include?(path)
  end

  def rtv(path)
    @rtv[path]
  end

  def take(option)
    if option.start_with?("--nfcxx-machine=") then @machine = option.delete_prefix("--nfcxx-machine=")
    elsif option.start_with?("--nfcxx-shim=") then @shim = option.delete_prefix("--nfcxx-shim=")
    elsif option.start_with?("--nfcxx-cuda-file=") then @files << option.delete_prefix("--nfcxx-cuda-file=")
    elsif option.start_with?("--nfcxx-cuda-dir=") then @dirs << option.delete_prefix("--nfcxx-cuda-dir=")
    elsif option.start_with?("--nfcxx-cuda-rtv=")
      path, version = option.delete_prefix("--nfcxx-cuda-rtv=").split("=", 2)
      @rtv[path] = version.to_s
    else
      return false
    end
    true
  end
end

# cuda_driver_wrap on argv (the arguments after the bundle re-run). Returns [plan, args]: plan is the commands the bash runs
# (the driver again, as EXEC), or nil when the link goes on with args (argv minus --cuda-driver=*). An error raises NfcxxExit
# with the bash's message and status; a note goes to stderr.
def cuda_driver_step(argv, env, facts)
  mode = env["NFCXX_CUDA_DRIVER"].to_s
  mode = "auto" if mode.empty?
  found = nil
  static = nil
  args = []
  argv.each do |a|
    if a.start_with?("--cuda-driver=")
      mode = a.delete_prefix("--cuda-driver=")
    elsif cuda_glob?(a, CUDA_LIBCUDA_PATTERNS)
      found = a
      args << a
    else
      static = a if cuda_glob?(a, CUDA_STATIC_PATTERNS)
      args << a
    end
  end
  unless %w[auto cudart libcuda].include?(mode)
    raise NfcxxExit.new("nfcxx: --cuda-driver=#{mode}: auto, cudart or libcuda", 2)
  end
  return [nil, args] if found.nil? || mode == "libcuda"

  # the toolkit: $CUDA_HOME, else the one the libcuda path is in, else /usr/local/cuda
  home = env["CUDA_HOME"].to_s
  if home.empty?
    if cuda_glob?(found, ["*/lib64/stubs/libcuda.so*", "*/lib64/libcuda.so*"])
      home = found[0...found.rindex("/lib64/")]
    elsif cuda_glob?(found, ["*/targets/*/lib/stubs/libcuda.so*"])
      home = found[0...found.rindex("/lib/stubs/")]
    end
    home = "/usr/local/cuda" unless !home.empty? && facts.file?("#{home}/include/cuda.h")
  end

  # the version is read from cuda_runtime_api.h; a missing header leaves it unknown (the bash reads it with || rtv=)
  header = "#{home}/include/cuda_runtime_api.h"
  rtv = facts.rtv(header)
  why = if facts.machine != "x86_64"
          "the shim is x86-64 only"
        elsif !facts.file?("#{home}/include/cuda.h") || !facts.file?("#{home}/include/cudaTypedefs.h")
          "no cuda.h and cudaTypedefs.h in #{home}/include"
        elsif !facts.file?(header)
          "no cuda_runtime_api.h in #{home}/include"
        elsif rtv.nil? || rtv.empty? || rtv.to_i < 12050
          "libcudart #{rtv.to_s.empty? ? "of unknown version" : rtv} is older than 12.5"
        elsif facts.shim.start_with?("error:")
          "the shim did not build: #{facts.shim.delete_prefix("error:")}"
        end
  if why
    raise NfcxxExit.new("nfcxx: --cuda-driver=cudart: #{why}", 1) if mode == "cudart"
    $stdout.flush
    $stderr.write("nfcxx: note: linking the CUDA driver library #{found} as named (#{why}; docs/notes/cuda-driver.md)\n")
    return [nil, args]
  end

  # every mention of libcuda goes; the first becomes the shim (and the static runtime, if the link has it, else -lcudart
  # with the toolkit's lib64 as a run path, when that directory exists)
  lib64 = "#{home}/lib64"
  replaced = []
  shimmed = false
  args.each do |a|
    unless cuda_glob?(a, CUDA_LIBCUDA_PATTERNS)
      replaced << a
      next
    end
    next if shimmed

    shimmed = true
    replaced << CUDA_SHIM_ARCHIVE
    if static
      replaced << static
    else
      replaced.push("-L#{lib64}", "-Wl,-rpath,#{lib64}") if facts.dir?(lib64)
      replaced << "-lcudart"
    end
  end
  [[["EXEC", ["ROOT/nfcxx", *replaced]]], args]
end

# records mode (the driver's, `--records --ld-available=... -- ARG...`): the loop alone, from an empty state, as NUL-terminated
# records. "s NAME=VALUE": a scalar the loop assigned. "a NAME=ELEMENT": an element an array got, in order. "x MESSAGE": an
# argument the loop refuses (the driver prints MESSAGE and exits 2; every refusal of the loop is status 2). "u OPTION": a
# value option given last (the driver ends as the bash does with set -u). "z": the end marker, written last and only on
# success; nothing is written before the loop has finished, so a record run never shows a partial state.
def run_records(argv, ld_available)
  state = LoopState.new
  run_loop(argv, state, ld_available)
  state.assigned.each { |name| $stdout.write("s#{name}=#{state.public_send(name)}\0") }
  LOOP_ARRAYS.each { |name| state.public_send(name).each { |x| $stdout.write("a#{name}=#{x}\0") } }
  $stdout.write("z\0")
  0
rescue NfcxxExit => e
  $stdout.write("x#{e.message}\0")
  0
rescue NfcxxMissing => e
  $stdout.write("u#{e.message}\0")
  0
end

# shell mode (the driver's, `--shell --ld-available=... -- ARG...`): the records of the loop as the shell statements that apply them to
# the driver's variables: the NFCXX_* option defaults (apply_option_environment, from the process environment), then each scalar the
# loop assigned, then each array element in order (appended). A refusal goes to standard
# error with status 2 (the driver ends with it, as before); a value option given last prints the statement that makes the driver
# end as the bash did (loop_no_value). The statements are the ones the bash read loop and apply loop made.
# nfld (docs/notes/nfld.md), which is this repository's, system (the host compiler's own linker: scripts/nfcxx-default-ld.rb), and the -fuse-ld=NAME values whose ld.NAME program is on PATH (command -v ld.NAME in the bash: an executable file, not a directory)
def ld_on_path(argv)
  names = argv.map { |a| a[/\A-fuse-ld=(.+)\z/, 1] }.compact.reject(&:empty?).uniq
  dirs = ENV.fetch("PATH", "").split(":")
  names.select do |n|
    n == "nfld" || n == "system" || dirs.any? do |d|
      f = File.join(d.empty? ? "." : d, "ld.#{n}")
      File.file?(f) && File.executable?(f)
    end
  end
end

def run_shell(argv, ld_available, env)
  state = LoopState.new
  apply_option_environment(state, env)
  run_loop(argv, state, ld_available)
  state.assigned.each { |name| $stdout.write("#{name}=#{Shellwords.escape(state.public_send(name).to_s)}\n") }
  LOOP_ARRAYS.each { |name| state.public_send(name).each { |x| $stdout.write("#{name}+=(#{Shellwords.escape(x)})\n") } }
  0
rescue NfcxxExit => e
  $stderr.write("#{e.message}\n")
  e.status
rescue NfcxxMissing => e
  $stdout.write("loop_no_value #{Shellwords.escape(e.message)}\n")
  0
end

# bash-state mode (the frozen body's argument loop, `--bash-state -- ARG...`): the state the loop leaves, as the shell statements
# that set the body's variables, from the same loop as the records (run_records). The body evals the output: a scalar the loop
# assigned is "NAME=VALUE", an array element is "NAME+=(VALUE)" in order, and a value option given last is a "loop_no_value OPTION"
# option given last is a refusal: "nfcxx: OPTION needs a value" on standard error, with status 1. A refusal is its message on
# standard error with status 2; a loop that does not finish (or a refusal with no message) is the stopped message with status 1. The loop's -fuse-ld= values are the ld.NAME
# programs on PATH. No NFCXX_* environment is read: the body's setup has set those variables already.
def run_bash_state(argv)
  state = LoopState.new
  run_loop(argv, state, ld_on_path(argv))
  state.assigned.each { |name| $stdout.write("#{name}=#{Shellwords.escape(state.public_send(name).to_s)}\n") }
  LOOP_ARRAYS.each { |name| state.public_send(name).each { |x| $stdout.write("#{name}+=(#{Shellwords.escape(x)})\n") } }
  0
rescue NfcxxExit => e
  return stopped_status if e.message.empty?  # the body treats an empty refusal as no refusal, and the loop as not finished

  $stderr.write("#{e.message}\n")
  2
rescue NfcxxMissing => e
  $stderr.write("nfcxx: #{e.message} needs a value\n")
  1
rescue StandardError
  stopped_status
end

def stopped_status
  $stderr.write("nfcxx: scripts/nfcxx-loop.rb stopped before its end (the argument state is incomplete)\n")
  1
end

# --pre-records (the driver's early exits, scripts/nfcxx-early-exit.rb pre): the state the pre check reads, as NUL-terminated
# records: "s NAME=VALUE" for ncpp, nobj, cfiles_n, cu_n, stdin_src and emit_hip (the body's names, early_records); "u PATH" for
# the first .cu input and "h FLAG" for each -I, -D or -U option (the --emit-hip route's flags). Status 0 when the loop finishes;
# otherwise 1, and nothing is written (the caller then leaves the checks to the body).
def run_pre_records(argv)
  state = LoopState.new
  run_loop(argv, state, ld_on_path(argv))
  emit_hip = state.emit_hip.to_s.empty? ? "0" : state.emit_hip.to_s
  { "ncpp" => state.ncpp, "nobj" => state.nobj, "cfiles_n" => state.cfiles.size, "cu_n" => state.cu_inputs.size,
    "stdin_src" => state.stdin_src, "emit_hip" => emit_hip }.each { |k, v| $stdout.write("s#{k}=#{v}\0") }
  $stdout.write("u#{state.cu_inputs.first}\0") unless state.cu_inputs.empty?
  state.cflags.each { |f| $stdout.write("h#{f}\0") if f.start_with?("-I", "-D", "-U") }
  0
rescue NfcxxExit, NfcxxMissing, StandardError
  1
end

# The state the loop leaves for these arguments, as a LoopState (no shell text): the Ruby API the driver calls.
# env is the NFCXX_* environment (a Hash); uid and tmpdir are the values the bash read from id and TMPDIR.
def loop_state(argv, env = {}, uid = "0", tmpdir = "", ld_available = [])
  state = LoopState.new
  apply_environment(state, env, uid, tmpdir)
  run_loop(argv.dup, state, ld_available)
end

def main(argv)
  if argv.first == "--bash-state"
    argv.shift
    argv.shift if argv.first == "--"
    return run_bash_state(argv)
  end
  if argv.first == "--pre-records"
    argv.shift
    argv.shift if argv.first == "--"
    return run_pre_records(argv)
  end
  if argv.first == "--fso"
    # the -fsyntax-only pre-loop (the bash runs it before its setup): fso_kind and fso_argv as shell statements, with the
    # scratch directory of the object as the token @@NFCXX_FSO_TMP@@ for the bash to replace
    argv.shift
    kind, cmd = syntax_only_plan(argv, "@@NFCXX_FSO_TMP@@") || ["NONE", []]
    $stdout.write("fso_kind=#{kind}\n")
    $stdout.write("fso_argv=(#{cmd.map { |w| Shellwords.escape(w) }.join(" ")})\n")
    return 0
  end
  records = argv.first == "--records"
  argv.shift if records
  shell = argv.first == "--shell"
  argv.shift if shell
  probe_ld = argv.first == "--probe-ld"
  argv.shift if probe_ld
  ld_available = []
  env = {}
  uid = "0"
  tmpdir = ""
  cuda_facts = CudaFacts.new
  # the configuration first: --ld-available=, --nfcxx-env=NAME=VALUE (repeated), --nfcxx-uid=, --nfcxx-tmpdir=
  while argv.first && argv.first.start_with?("--ld-available=", "--nfcxx-")
    option = argv.shift
    if option.start_with?("--ld-available=")
      ld_available = option[15..].split(",")
    elsif option.start_with?("--nfcxx-env=")
      name, value = option[12..].split("=", 2)
      env[name] = value.to_s
    elsif option.start_with?("--nfcxx-uid=")
      uid = option[12..]
    elsif option.start_with?("--nfcxx-tmpdir=")
      tmpdir = option[15..]
    elsif cuda_facts.take(option) then nil
    else
      raise NfcxxUnported, option
    end
  end
  if records
    argv.shift if argv.first == "--"
    return run_records(argv, ld_available)
  end
  if shell
    argv.shift if argv.first == "--"
    # --probe-ld: the ld.NAME programs for -fuse-ld=NAME are looked up on PATH here (the driver used command -v)
    ld_available = ld_on_path(argv) if probe_ld
    return run_shell(argv, ld_available, ENV.to_h.merge(env))
  end
  plan = syntax_only_plan(argv)
  plan = [plan] if plan
  plan ||= bundle_plan(argv)
  plan, argv = cuda_driver_step(argv, env, cuda_facts) unless plan
  if plan
    plan.each { |kind, cmd| $stdout.write("#{kind} #{cmd.join(" ")}\n") }
    return 0
  end
  emit(loop_state(argv, env, uid, tmpdir, ld_available))
  0
rescue NfcxxExit => e
  $stdout.flush
  $stderr.write("#{e.message}\n") unless e.message.empty?
  e.status
rescue NfcxxUnported => e
  $stdout.flush
  $stderr.write("unported: #{e.message}\n")
  3
rescue NfcxxMissing => e
  $stdout.flush
  $stderr.write("nfcxx: #{e.message} needs a value\n")
  1
end

# main in this process, for the driver (scripts/nfcxx.rb, scripts/nfcxx-setup-args.rb): what `ruby scripts/nfcxx-loop.rb ARG...`
# writes and its exit status, as [stdout, stderr, status], without starting a Ruby for it (a dozen milliseconds each, and the
# driver asks several times per compile). The output strings are tagged as a pipe's would be (the default external encoding).
# An error that would end the script's process (an exception main does not rescue) is status 1 with its message.
def loop_main_captured(argv)
  require "stringio"
  out = StringIO.new(String.new(encoding: Encoding::BINARY))
  err = StringIO.new(String.new(encoding: Encoding::BINARY))
  saved = [$stdout, $stderr]
  $stdout = out
  $stderr = err
  status = begin
    # with the top level as self, as in the script: a caller's own methods (NfcxxSetupArgs.loop_state) must not stand in for
    # this file's functions of the same name
    TOPLEVEL_BINDING.receiver.send(:main, argv.dup)
  rescue StandardError => e
    err.write(e.full_message(highlight: false))
    1
  ensure
    $stdout, $stderr = saved
  end
  [out.string.force_encoding(Encoding.default_external), err.string.force_encoding(Encoding.default_external), status]
end

if __FILE__ == $PROGRAM_NAME
  rc = main(ARGV)
  exit(rc) if rc != 0
end
