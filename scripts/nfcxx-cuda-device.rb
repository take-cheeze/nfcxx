#!/usr/bin/env ruby
# nfcxx's CUDA device build, ported from the CUDA helpers in nfcxx: cu_prepare (where the copy goes), cu_rewrite (the host
# copy, the device unit, the toolkit's version macros, the device image), cu_device_build (the device IR, the modules,
# ptxas), cu_amd_build (the amdgcn image), ir_opt_device and cu_device_key (the device image cache key). The bash driver
# calls --execute for each .cu input (cu_rewrite) and --cu-dir for the copy's directory (cu_prepare). The bash originals are
# kept as tests/nfcxx-cuda-device/nfcxx-bash (the oracle of tests/nfcxx-cuda-device/run.sh and key.sh).
#
# The port prints the commands the bash would run, one per line (tab-separated with --tabs, for scripts/nfcxx-run.rb; with
# spaces otherwise, as the test's oracle prints them):
#   RUN ARGV...   a command: the rewriter, pathb-dump, pathb-ir-opt (through ruby), pathb-ptx-emit, pathb-amdgpu-emit,
#                 ptxas, clang, mkdir, mv and rm; RUN ensure_tool DIR OUT is the bash's ensure_tool (runner: builds when stale)
#   CP ARGV...    a cp (CP -R for a directory): the device IR kept by NFCXX_KEEP_DEVICE_IR, the device image cache entry
#   JOBS N        the ptxas jobs (NFCXX_PTXAS_JOBS, default 4): the bash assembles the groups through xargs -P N
#   OUT FILE      the next RUN's standard output goes to FILE (the bash's > FILE); APP FILE: >> FILE
#   ENV1 NAME=V   the next RUN's environment has NAME=V (the bash's NAME=V cmd), e.g. NFCXX_SM for the device rewrite
# A plan is run in phases, because the kernel and group names are made by the commands themselves:
#   --phase=prep   the host copy and the device unit (the rewriter); the kernel list is then read from the device unit
#   --phase=emit   the device IR and the module images (needs --kernel facts, from that list)
#   --phase=finish the ptxas run of each group, the device image cache store and the embedding into the copy (needs --group
#                  facts, the group files)
#   --phase=all    the three together (the tests' default; needs both kind of facts)
# Nothing here runs a tool in text mode. The facts of the tree are inputs, as the other ports take them:
#   --nfcxx-file=PATH, --nfcxx-dir=PATH   the paths that exist (a cache entry, a CUDA header); --live reads the file system
#   --kernel=NAME                         the kernels the rewriter listed, in order (none: no device image)
#   --group=NAME                          the group files the emitter wrote (gNNNN.ptx; the bash lists them in glob order)
#   --cache-key=KEY                       the device image cache key (text mode; --execute computes it, as cu_device_key)
# The environment is read from --nfcxx-env=NAME=VALUE (the variables the bash reads: NFCXX_SM, NFCXX_PTXAS, NFCXX_CUDA_*,
# NFCXX_OBFUSCATE_*, NFCXX_CU_CACHE, CUDA_HOME, HOME, XDG_CACHE_HOME, RUBY, ...). The options --obfuscate-kernels,
# --promote-slots=V, --unroll=V, --struct-slots=V and --ir-opt=V are the driver's own arguments, as the bash reads them.
# The toolkit's version macros are read from the header files that exist (their text, not a tool's output).
# The temporary directory of the bash (cudatmp) is --tmp=DIR. The PID of a cache store (.tmp.$$) prints as PID.
#
# --execute (what nfcxx's cu_rewrite does): the plan is run, group by group, with scripts/nfcxx-run.rb. A group is one
# command, or the commands the bash runs between two of its checks; a failed group stops with the bash's status (and the
# bash's message, when it has one), and ptxas runs every group before it stops, as xargs does (status 123). Each stage the
# bash traces (trace_start / trace_end) is a span of scripts/trace.rb, recorded in the bash's order with the bash's name.
# The copy, the temporary directory, the groups directory (--keep-dir, the copy's directory with -c), the trace unit and
# the driver's PID are the bash's (--copy, --tmp, --keep-dir, --trace-unit, --bash-pid); the cache log is --cache-log=FILE.
#
#   ruby scripts/nfcxx-cuda-device.rb [OPTION]... SRC.cu
#   ruby scripts/nfcxx-cuda-device.rb --cu-dir=OBJ    prints the directory of the copy of a -c compile of OBJ (cu_prepare)
#   --root=DIR                nfcxx's root
#   --tmp=DIR                 the temporary directory
#   --tabs                    tab-separated lines
#   --phase=prep|emit|finish|all
#   --live                    the facts are the file system's (exists? is File.exist?)
#   --nfcxx-env=NAME=VALUE    the environment (repeated)
#   --cflag=ARG               a cflags word, in order (-I, -D and -U are used; repeated)
#   --compile --out=PATH      -c and its -o: the copy and the groups go to the cache (NFCXX_CU_CACHE)
#   --ir-opt=V                --ir-opt (default inline,sroa; off turns the IR passes off)
#   --obfuscate-kernels       the driver's option (NFCXX_OBFUSCATE_KERNELS=1 is the environment's)
#   --promote-slots=V, --unroll=V, --struct-slots=V   the driver's options (the environment's values otherwise)
#   --cache-dir=DIR           the device image cache (--cache)
#   --cache-key=KEY           its key (text mode; cu_device_key)
#   --nfcxx-file=PATH, --nfcxx-dir=PATH, --kernel=NAME, --group=NAME
#   --execute                 runs the plan (the bash's cu_rewrite); --copy=PATH, --keep-dir=DIR, --trace-unit=U,
#                             --bash-pid=N, --cache-log=FILE: the driver's values for --execute
# Exit: 0; 2 with nfcxx's message; 3 with "unported: ..." for what is not ported (text mode: the AMD GPU's architecture and
# the amdgcn clang when NFCXX_AMDGPU_ARCH and NFCXX_AMDGPU_CLANG are not set, and a device image cache without --cache-key).

require "digest"
require "zlib"
require "fileutils"
require "stringio"
require "etc"
require "open3"
require "rbconfig"
require "securerandom"
require_relative "nfcxx-cuda-sm"
require_relative "trace"
require_relative "amdgpu-env"
require_relative "driver-state"
require "stringio"
require_relative "nfcxx-cu-apply"
require_relative "nfcxx-state"

RUNNER_PATH = File.expand_path("nfcxx-run.rb", __dir__)

class CudaUnported < StandardError; end
class CudaRefused < StandardError; end

# A stop of --execute: the driver's status. Its message (the bash's) is printed already.
class CudaStop < StandardError
  attr_reader :status

  def initialize(status)
    super("stop #{status}")
    @status = status
  end
end

# bash's printf %q for one argument (bash 5.2 in the C locale): empty is '', the shell's specials and a leading # or ~ are
# backslashed, and a control or non-ASCII byte is $'...' with octal escapes.
def bash_quote(s)
  return "''" if s.empty?

  if s.b.match?(/[^\x20-\x7e]/n)
    body = s.bytes.map do |b|
      case b
      when 0x5c then "\\\\"
      when 0x27 then "\\'"
      when 0x0a then "\\n"
      when 0x09 then "\\t"
      when 0x0d then "\\r"
      when 0x20..0x7e then b.chr
      else format("\\%03o", b)
      end
    end
    return "$'#{body.join}'"
  end
  # always: the shell's specials (a comma too); at the start: # and ~; after = or :, ~ (a tilde expansion of an assignment)
  s.gsub(/[ !"$&'()*,;<>?\[\\\]^`{|}]|\A[#~]|(?<=[=:])~/) { "\\#{$&}" }
end

# realpath -m (DriverState.realpath_m)
def realpath_m(path) = DriverState.realpath_m(path)

# cu_prepare's directory of the copy of a -c compile of OBJ (the per-user cache, keyed by the absolute object path)
def cu_dir(obj, env = ENV)
  key = Digest::SHA1.hexdigest("#{realpath_m(obj)}\n")[0, 16]
  cache = nonempty(env["NFCXX_CU_CACHE"]) ||
          "#{nonempty(env["XDG_CACHE_HOME"]) || "#{nonempty(env["HOME"]) || "/tmp"}/.cache"}/nfcxx"
  "#{cache}/cu/#{key}"
end

def nonempty(v) = (v.nil? || v.empty?) ? nil : v

# cu_prepare's per-input data: for each .cu input, the directory of its source (realpath of its dirname: the -I that quoted
# includes need) and its copy, DIR/<name without .cu>.cpp. Driver-state groups: "sdirs" and "copies", one value per input.
# A source directory that does not exist ends the step with realpath's message and status 1 (nfcxx runs under set -e).
def cu_copies(dir, srcs)
  sdirs = srcs.map do |s|
    DriverState.gnu_realpath(File.dirname(s))
  rescue SystemCallError
    raise CuCopiesFailed, "realpath: #{File.dirname(s)}: No such file or directory"
  end
  copies = srcs.map { |s| "#{dir}/#{File.basename(s, ".cu")}.cpp" }
  [sdirs, copies]
end

class CuCopiesFailed < StandardError; end

# cu_prepare's loop (slice 5): for each .cu input, in order, the -I of its source directory is added to the flags, and the
# rewrite runs with the options of rewrite_argv (in this process: plan_for(o).execute). The state comes in as records (the
# inputs, the directory, the flags, the rewrite's settings, the preinclude list, cuda_opts and whether the EDG launch is
# on) and goes back as the groups sdirs, copies, cuda and preinc. A failing rewrite stops with its status.
def cu_prepare_run(g)
  inputs = g["inputs"] || []
  dir = (g["dir"] || [])[0]
  sdirs, copies = cu_copies(dir, inputs)
  cflags = (g["cflags"] || []).dup
  root = (g["root"] || [])[0]
  hdr = "#{root}/lib/cuda/nfcxx_cuda.h"
  preinc = (g["preinc"] || []).dup
  cuda = (g["cuda"] || []).dup
  inputs.each_with_index do |src, i|
    cflags << "-I#{sdirs[i]}"
    rg = g.merge("cflags" => cflags, "copy" => [copies[i]])
    o = parse_options(rewrite_argv(rg) + [src])
    status = plan_for(o).execute
    return [nil, status] unless status == 0
    cuda = ["--cuda"] if (g["edg_launch"] || []).first == "1"
    preinc << hdr unless preinc.include?(hdr)
  end
  [[["sdirs", sdirs], ["copies", copies], ["cuda", cuda], ["preinc", preinc]], 0]
end

# cu_prepare's state (the driver's values, as key=value arguments; a list is its values joined by ASCII 31, an empty list is
# empty): the state records the driver's state_put wrote, read back as the groups cu_prepare_run takes. ir_opt is a group
# with its value only when ir_opt_set is 1 (the driver's --ir-opt, even when empty).
def cu_state_groups(a)
  s = ->(k) { a[k].to_s }
  list = ->(k) { s[k].empty? ? [] : s[k].split("\x1f", -1) }
  st = NfcxxState.new
  st.add("root", s["root"]).add("tmp", s["tmp"]).add("keep", s["keep"]).add("bash_pid", s["bash_pid"])
  st.add("trace_unit", s["trace_unit"]).add("dir", s["dir"])
  st.add("inputs", *list["inputs"]).add("cflags", *list["cflags"])
  st.add("obfuscate", s["obfuscate"])
  st.add("ir_opt", *(s["ir_opt_set"] == "1" ? [s["ir_opt"]] : []))
  st.add("promote_slots", s["promote_slots"]).add("unroll", s["unroll"]).add("struct_slots", s["struct_slots"])
  st.add("cache_dir", s["cache_dir"]).add("cache_log", s["cache_log"])
  st.add("preinc", *list["preinc"]).add("cuda", *list["cuda"])
  st.add("edg_launch", s["edg_launch"])
  DriverState.read_groups(st.records)
end

# cu_rewrite's --execute options (the bash built them from the driver's state; the bash now writes that state as records,
# with state_put, and runs this): the root, the temporary and copy directories, the keep directory, the bash's pid, the trace
# unit, one --cflag per word, --obfuscate-kernels when the flag is set, --ir-opt when it is set (even empty), the promotion,
# unrolling and struct-slot settings, and the cache options when they are not empty. The source is appended by the bash.
def rewrite_argv(g)
  s = ->(n) { (g[n] || [])[0] }
  argv = ["--execute", "--root=#{s["root"]}", "--tmp=#{s["tmp"]}", "--copy=#{s["copy"]}", "--keep-dir=#{s["keep"]}",
          "--bash-pid=#{s["bash_pid"]}", "--trace-unit=#{s["trace_unit"]}"]
  (g["cflags"] || []).each { |f| argv << "--cflag=#{f}" }
  argv << "--obfuscate-kernels" if s["obfuscate"] == "1"
  argv << "--ir-opt=#{s["ir_opt"]}" if (g["ir_opt"] || []).any?
  argv += ["--promote-slots=#{s["promote_slots"]}", "--unroll=#{s["unroll"]}", "--struct-slots=#{s["struct_slots"]}"]
  argv << "--cache-dir=#{s["cache_dir"]}" unless s["cache_dir"].to_s.empty?
  argv << "--cache-log=#{s["cache_log"]}" unless s["cache_log"].to_s.empty?
  argv
end


class CudaDevicePlan
  PHASES = %i[all prep emit finish].freeze
  attr_reader :copy, :dev, :groups_dir   # the paths the plan writes (set by run)

  def initialize(opts)
    @root = opts.fetch(:root)
    @tmp = opts.fetch(:tmp)
    @env = opts.fetch(:env)
    @files = opts.fetch(:files)
    @dirs = opts.fetch(:dirs)
    @live = opts.fetch(:live, false)
    @tabs = opts.fetch(:tabs, false)
    @phase = opts.fetch(:phase, :all)
    @cflags = opts.fetch(:cflags).dup
    @kernels = opts.fetch(:kernels)
    @groups = opts.fetch(:groups).sort
    @compile = opts.fetch(:compile)
    @out = opts[:out]
    @ir_opt = opts[:ir_opt]
    @obfuscate = opts.fetch(:obfuscate, false)
    @promote = opts[:promote]
    @unroll = opts[:unroll]
    @struct_slots = opts[:struct_slots]
    @cache_dir = opts[:cache_dir]
    @cache_key = opts[:cache_key]
    @src = opts.fetch(:src)
    # --execute: the bash's own facts (the copy, the groups directory, the trace, the cache log) and the live file system
    @exec = opts.fetch(:exec, false)
    @copy_opt = opts[:copy]
    @keep_dir = opts[:keep_dir]
    @trace_unit = opts[:trace_unit] || ""
    @bash_pid = opts[:bash_pid] || Process.pid
    @cache_log = opts[:cache_log]
    @append_src_dir = opts.fetch(:append_src_dir, true)
    @seed = nil
    @lines = []
    @pending = nil     # execute: the commands of the group being built
    @plan_n = 0
    @live = true if @exec
    @tabs = true if @exec
  end

  # The lines of the plan for the phase: the copy and the device unit, then the device image. With --execute the plan runs
  # instead, and the lines are not kept (execute returns the status).
  def run
    raise CudaRefused, "unknown phase #{@phase}" unless PHASES.include?(@phase)

    setup
    return execute_plan if @exec

    prep if %i[all prep].include?(@phase)
    return @lines if @phase == :prep || @kernels.empty?

    device_build if %i[all emit].include?(@phase)
    finish if %i[all finish].include?(@phase)
    @lines
  end

  # --key: the device image cache key of this unit (cu_device_key), with the options and the environment the driver has
  def key_only
    setup
    device_key
  end

  # The names and the tool paths of the unit, from the options and the environment (run, key_only).
  def setup
    @base = File.basename(@src, ".cu")
    @dir = @tmp
    if @exec
      @cu_keep = @keep_dir || ""
      @dir = @cu_keep.empty? ? @tmp : @cu_keep
      @copy = @copy_opt
      @dev = "#{@tmp}/#{@base}.dev"
    elsif @compile
      obj = @out || "#{@base}.o"
      @dir = cu_dir(obj, @env)
    end
    @cu_keep ||= @compile ? @dir : ""
    @cflags << "-I#{File.realpath(File.dirname(@src))}" if @append_src_dir
    @copy ||= "#{@dir}/#{@base}.cpp"
    @dev ||= "#{@tmp}/#{@base}.dev"
    @sm = env("NFCXX_SM", "75")
    @ptxas = env("NFCXX_PTXAS") || "#{env("CUDA_HOME") || "/usr/local/cuda"}/bin/ptxas"
    @ext = env("NFCXX_CUDA_JIT", "0") == "1" ? "ptx" : "cubin"
    @groups_dir = "#{@cu_keep.empty? ? @tmp : @cu_keep}/#{@base}.groups"
    @incs = @cflags.select { |f| f.start_with?("-I") }
    @defs = @cflags.select { |f| f.start_with?("-D", "-U") }
    @ver = version_opts(@incs, @defs)
    @obf = obfuscate_opts
    @rw = env("NFCXX_CUDA_EDG_LAUNCH", "1") == "1" ? ["--edg-launches"] : []
    @hs = env("NFCXX_CUDA_HOST_SYMBOLS") ? ["--host-symbols=#{env("NFCXX_CUDA_HOST_SYMBOLS")}"] : []
  end

  # --execute: the bash's cu_rewrite, run (see the header). Returns the driver's status.
  def execute
    run
    0
  rescue CudaStop => e
    e.status
  end

  private

  def env(name, default = nil)
    v = @env[name]
    (v.nil? || v.empty?) ? default : v
  end

  def amd? = env("NFCXX_CUDA_TARGET", "nvidia") == "amdgpu"
  def vulkan? = env("NFCXX_CUDA_TARGET", "nvidia") == "vulkan"
  # an Apple GPU, through Metal (docs/notes/cuda-metal.md)
  def metal? = env("NFCXX_CUDA_TARGET", "nvidia") == "metal"
  # a processor that is no GPU: this one (cpu) or a Hexagon DSP (docs/notes/cuda-cpu.md)
  def cpu? = %w[cpu hexagon].include?(env("NFCXX_CUDA_TARGET", "nvidia"))
  def hexagon? = env("NFCXX_CUDA_TARGET", "nvidia") == "hexagon"
  # not NVIDIA's: one image for all the kernels, and no PTX
  def one_image? = amd? || vulkan? || metal? || cpu?

  def emit_line(kind, argv)
    line = [kind, *argv].join(@tabs ? "\t" : " ")
    if @exec
      raise "internal: a command outside a group (--execute)" if @pending.nil?

      @pending << line
    else
      @lines << line
    end
  end

  def run_cmd(*argv)
    emit_line("RUN", argv)
  end

  def cp(*argv)
    emit_line("CP", argv)
  end

  # OUT, APP and ENV1 are the prefixes of the next RUN (the bash's redirection and environment prefix)
  def out_to(file) = emit_line("OUT", [file])
  def app_to(file) = emit_line("APP", [file])
  def env1(name, value) = emit_line("ENV1", ["#{name}=#{value}"])

  def exists?(path)
    return File.exist?(path) if @live

    @files.include?(path) || @dirs.include?(path)
  end

  def rewriter = "#{@root}/build/cuda-rewrite"
  def pathb_dump = "#{@root}/scripts/pathb-dump.rb"
  def ptx_emit = "#{@root}/build/pathb-ptx-emit"

  # the bash's ensure_tool: always called; the runner decides whether the tool is stale
  def ensure_tool(dir, out)
    run_cmd("ensure_tool", dir, out)
  end

  # ---- execute: groups, spans and the bash's messages

  # A group of commands, in the bash's order. In text mode its commands are the plan's lines and the block only builds them.
  # In execute mode they run now, as one plan: a failure stops with fail_status (default: the command's status) and fail,
  # the bash's message on stderr. soft: the failure is returned and the bash goes on (cache store, ptxas).
  # err: a file for the commands' standard error (nil: this process's).
  def group(fail: nil, fail_status: nil, soft: false, err: nil)
    unless @exec && @pending.nil?
      yield
      return 0
    end

    @pending = []
    begin
      yield
      lines = @pending
    ensure
      @pending = nil
    end
    st = run_group(lines, err)
    return 0 if st.zero?
    return st if soft

    $stderr.puts(fail) if fail
    raise CudaStop.new(fail_status || st)
  end

  def run_group(lines, err = nil)
    return 0 if lines.empty?

    file = File.join(@tmp, "plan-#{@plan_n += 1}.plan")
    File.write(file, lines.join("\n") + "\n")
    system(RbConfig.ruby, RUNNER_PATH, "--root=#{@root}", "--tmp=#{@tmp}", "--plan=#{file}", **(err ? { err: err } : {}))
    $?.exitstatus || 128 + ($?.termsig || 0)
  end

  # the bash's trace_start / trace_end around a stage: a span of scripts/trace.rb (its unit and the driver's pid, as the bash's).
  # name may be a proc, evaluated after the stage (the emitter's group count).
  def with_span(name)
    return yield unless @exec

    t0 = NfccxxTrace.start(@env)
    yield
    label = name.respond_to?(:call) ? name.call : name
    NfccxxTrace.span(t0, label, "cuda", unit: @trace_unit, pid: @bash_pid, env: @env)
  end

  # the bash's cache_log: one line appended under a lock directory (parallel compiles share the file)
  def cache_log(text)
    return unless @exec && @cache_log && !@cache_log.empty?

    lock = "#{@cache_log}.lock"
    sleep 0.05 until (Dir.mkdir(lock) rescue nil)
    begin
      File.open(@cache_log, "a") { |f| f.write(text + "\n") }
    ensure
      Dir.rmdir(lock) rescue nil
    end
  end

  def exec_fail(status, message)
    $stderr.puts message
    raise CudaStop.new(status)
  end

  # the stages of --execute: the host copy, the device unit, then the device image (the bash's cu_rewrite). The copy is
  # written in place (prep truncates it, finish appends the images), so two compiles of one object, which share the copy's
  # path, would interleave and append the images twice (a parallel build that repeats a unit). A lock beside the copy
  # serializes the stages; the host compile that reads the copy afterwards is not under it.
  def execute_plan
    File.open("#{@copy}.lock", File::RDWR | File::CREAT, 0o644) do |lock|
      lock.flock(File::LOCK_EX)
      execute_device_stages
    end
  end

  def execute_device_stages
    return lto_stages if lto?

    prep
    kfile = "#{@dev}.kernels"
    if File.size?(vars_file)   # device variables (docs/notes/cuda-lto.md)
      raw_ir
      return unit_image("#{@dev}.errors")
    end
    return [] unless File.size?(kfile)   # the bash's [ -s "$dev.kernels" ] || return 0

    @kernels = File.readlines(kfile, chomp: true).reject(&:empty?)
    return [] if @kernels.empty?

    if one_image?
      device_build
    else
      device_build
      finish
    end
    []
  end

  # ---- -flto and device variables (docs/notes/cuda-lto.md)

  # -flto: the object also carries the unit's device IR, and a unit that needs other units has its image made by the link
  def lto? = @exec && env("NFCXX_LTO") == "1"

  # no image of its own whatever it calls: -fno-fat-lto-objects, or a source on a link's command line (its object is the
  # command's own temporary), as the host code's slim objects
  def lto_slim?
    slim = env("NFCXX_LTO_SLIM")
    slim ? slim == "1" : @cu_keep.empty?
  end

  # The settings that the link repeats: units are compiled together only when all of them are the same
  def lto_settings
    target = vulkan? || metal? || cpu? ? { "NFCXX_CUDA_TARGET" => env("NFCXX_CUDA_TARGET") } : amd? ? { "NFCXX_CUDA_TARGET" => "amdgpu", "NFCXX_AMDGPU_ARCH" => amd_tools[0] } : { "NFCXX_SM" => @sm }
    target.merge(
      "NFCXX_CUDA_JIT" => env("NFCXX_CUDA_JIT", "0") == "1" ? "1" : "0", "NFCXX_INLINE_DEVICE" => env("NFCXX_INLINE_DEVICE", "1"),
      "NFCXX_INLINE_DEPTH" => env("NFCXX_INLINE_DEPTH", ""), "NFCXX_INLINE_SMALL" => env("NFCXX_INLINE_SMALL", ""),
      "NFCXX_PROMOTE_SLOTS" => promote_slots, "NFCXX_UNROLL" => unroll, "NFCXX_STRUCT_SLOTS" => struct_slots,
      "NFCXX_CUDA_FMAD" => fmad, "NFCXX_CUDA_FAST_MATH" => fast_math, "NFCXX_CUDA_CHECKS" => device_checks,
      "NFCXX_CUDA_CHECK_MERGE" => check_merge, "NFCXX_CUDA_ASSUME_SINK" => assume_sink, "NFCXX_CUDA_HOIST_PARTS" => hoist_parts,
      "NFCXX_CUDA_DEAD_FRAME" => dead_frame, "NFCXX_CUDA_CHECK_PROVE" => check_prove,
      "NFCXX_CUDA_CHECK_BRANCH_FACTS" => check_branch_facts, "NFCXX_CUDA_CHECK_VOTE" => check_vote,
      "NFCXX_CUDA_RANGE_FOLD" => range_fold, "NFCXX_CUDA_NC" => read_only_cache, "NFCXX_CUDA_UNSWITCH" => unswitch,
      "NFCXX_CUDA_RUNTIME_UNROLL" => runtime_unroll, "NFCXX_CUDA_OCCUPANCY" => occupancy,
      "NFCXX_CUDA_GROUP_LINES" => env("NFCXX_CUDA_GROUP_LINES", ""),
      "NFCXX_CUDA_MAX_CONST_BYTES" => env("NFCXX_CUDA_MAX_CONST_BYTES", "65536"),
      "NFCXX_CUDA_MAX_PTX_LINES" => env("NFCXX_CUDA_MAX_PTX_LINES", "1000000"), "IR_OPT" => @ir_opt || "inline,sroa"
    )
  end

  # The kernel of a module that has device variables and no kernel: the emitters start from kernels
  NO_KERNEL = "__nfcxx_no_kernel"
  EMPTY_KERNEL = "\n(function \"#{NO_KERNEL}\"\n  (ret void)\n  (params)\n  (return))\n"

  # The stages under -flto, and those of a unit with device variables (the other units: device_build and finish). The host
  # copy, the device unit with the functions other units can call, its IR, the image when the unit is whole, then the tail.
  def lto_stages
    host_copy
    errors = "#{@dev}.errors"
    # The functions no kernel of this unit reaches are compiled for the other units only. When the device pass refuses them,
    # the unit is built as without -flto, and a link that needs one says that no unit defines it.
    unless device_unit(["--exports"], err: errors) && raw_ir(err: errors)
      if env("NFCXX_LTO_VERBOSE") == "1"
        warn "nfcxx: -flto: #{@src}: the device functions for other units are left out:\n#{File.read(errors)}"
      end
      device_unit([])
      return [] unless File.size?("#{@dev}.kernels") || File.size?(vars_file)

      raw_ir
    end
    unit_image(errors)
  end

  def vars_file = "#{@dev}.kernels.vars"

  # The unit's IR, from the cache when it has it (--cache)
  def raw_ir(err: nil)
    @unit_key = nil
    if cache_dir_set?
      @unit_key = image_key("unit")
      have = "#{@cache_dir}/cu-device/#{@unit_key}/raw"
      if File.file?(have)
        FileUtils.cp(have, "#{@dev}.ir")
        return true
      end
    end
    device_ir(err: err)
  end

  def unit_image(errors)
    ir = File.binread("#{@dev}.ir")
    return [] unless ir.match?(/^\((?:function|global) "/)

    @kernels = File.readlines("#{@dev}.kernels", chomp: true).reject(&:empty?)
    names = kernel_names(ir)
    vars = variables(ir)
    missing = missing_variables(ir)
    unless lto? || missing.empty?
      exec_fail(3, "refused: device variable #{missing[0]} is defined in no part of this unit: -flto compiles it with the unit that defines it")
    end
    return [] if names.empty? && vars.empty? && !lto?

    # A variable is one object for all the units that name it, so with -flto the link makes the image of a unit that has one
    whole = !lto? || (!lto_slim? && !names.empty? && vars.empty? && missing.empty?)
    whole = false if whole && !build_image("#{@dev}.ir", names, vars.map(&:last), err: errors, any: false, key: @unit_key, raw: ir)
    cache_put("#{@cache_dir}/cu-device/#{@unit_key}", ir, false) if @unit_key && !whole
    group(fail_status: 1) { ensure_tool("#{@root}/tools/pathb-ptx-emit", ptx_emit) }
    form = []
    if lto?
      id = lto_payload(ir, whole, names, vars.map(&:last))
      form << "--payload=#{lto_payload_file}"
    end
    form += whole ? ["--groups=#{@groups_dir}", "--ext=#{image_ext}"] : ["--lto=#{id}"]
    unless vars.empty?
      # (the emitter's symbol of an IR name has no other characters than the name's own here)
      File.write("#{@dev}.vars", vars.map { |host, name| "#{host}\t#{name}\n" }.join)
      form << "--vars=#{@dev}.vars"
    end
    with_span("pathb-ptx-emit --embed: #{File.basename(@src)}") do
      group do
        app_to(@copy)
        run_cmd(ptx_emit, "--embed", *form, "#{@dev}.embed.ir", "#{@dev}.kernels", "#{@dev}.kernels.addr")
      end
    end
    []
  end

  # The IR names of the unit's kernels (the embed's rule: the plain name, or a mangled one that starts with it)
  def kernel_names(ir)
    heads = ir.scan(/^\(function "(?:[^"\\]|\\.)*"/)
    File.binwrite("#{@dev}.embed.ir", heads.map { |h| "#{h})\n" }.join)   # what the embed reads of it
    names = heads.map { |h| h[/"(.*)"/m, 1] }
    by_plain = names.group_by { |n| n =~ /\A_Z(\d+)/ ? $'[0, $1.to_i] : n }
    @kernels.map do |k|
      hits = ((by_plain[k] || []) + (names.include?(k) ? [k] : [])).uniq
      exec_fail(3, "refused: kernel #{k}: #{hits.size} device functions match") unless hits.size == 1
      hits[0]
    end
  end

  # The device variables that the unit defines: [[host expression, IR name], ...]. A name is as the source has it at file
  # scope, and mangled in a namespace: _ZN1n1vE, with components of the front end's own for an internal one.
  def variables(ir)
    return [] unless File.size?(vars_file)

    by_path = {}
    ir.scan(/^\(global "((?:[^"\\]|\\.)*)"([^\n]*)/) do |name, rest|
      next if rest.include?(" (extern)")
      parts = [name]
      if name.start_with?("_ZN")
        parts = []
        s = name.delete_prefix("_ZN")
        while (n = s[/\A\d+/])
          parts << s[n.size, n.to_i]
          s = s[(n.size + n.to_i)..].to_s
        end
        parts.reject! { |x| x.start_with?("_INTERNAL_") }
        parts.map! { |x| x.start_with?("_GLOBAL__N_") ? "-" : x }
      end
      by_path[parts.join("::")] ||= name
    end
    File.readlines(vars_file, chomp: true).filter_map do |l|
      host, path, name = l.split("\t", -1)
      # (the front end drops a static one that no device code names)
      found = by_path[path.empty? ? name : "#{path}::#{name}"] and [host, found]
    end
  end

  # The variables that the unit's code names and another unit defines
  def missing_variables(ir)
    # (the C++ runtime's tables of type information are no variables of a unit: a class's type information names them)
    ir.scan(/^\(global "((?:[^"\\]|\\.)*)"[^\n]* \(extern\)/).flatten.select { |n| ir.include?("@\"#{n}\"") && !n.start_with?("_ZTVN10__cxxabiv1") }
  end

  def image_ext = vulkan? ? "nvk" : metal? ? "nmt" : cpu? ? "nck" : amd? ? "hsaco" : @ext

  # The images of the module in the file IR, in @groups_dir with groups.txt, for the kernels NAMES and the variables VARS (IR
  # names). KEY: its entry in the cache, or nil; RAW is stored there too. Returns false as emit_groups does.
  def build_image(ir, names, vars, err: nil, any: false, key: nil, raw: nil)
    entry = key && "#{@cache_dir}/cu-device/#{key}"
    if entry && File.file?("#{entry}/groups/groups.txt")
      FileUtils.rm_rf(@groups_dir)
      FileUtils.cp_r("#{entry}/groups", @groups_dir)
      cache_log("== #{@base}.cu device image\nkey #{key}\nhit")
      return true
    end
    if names.empty?
      File.open(ir, "ab") { |f| f.write(EMPTY_KERNEL) }
      names = [NO_KERNEL]
    end
    roots = "#{@dev}.roots"
    File.write(roots, names.map { |k| "#{k}\n" }.join)
    ir_opt(ir, err: err, roots: roots)
    opts = names.map { |k| "--kernel-ir=#{k}" } + vars.map { |v| "--var=#{v}" }
    done = vulkan? ? vulkan_image(ir, names, opts, err: err, any: any) : metal? ? metal_image(ir, names, opts, err: err, any: any) : cpu? ? cpu_image(ir, names, opts, err: err, any: any) : amd? ? amd_image(ir, names, opts, err: err, any: any) : emit_groups(ir, opts, err: err, any: any)
    assemble_groups(err: any ? err : nil) if done && !one_image?
    if entry
      cache_log("== #{@base}.cu device image\nkey #{key}\nmiss")
      cache_put(entry, raw, done)
    end
    done
  end

  # Adds the unit's IR (RAW) and, with GROUPS, the images to a cache entry. Each part appears at once (a rename), so a partial
  # copy is never a hit; a failure is a miss next time.
  def cache_put(entry, raw, groups)
    FileUtils.mkdir_p(entry)
    tmp = "#{entry}/tmp.#{Process.pid}"
    if raw && !File.exist?("#{entry}/raw")
      File.binwrite(tmp, raw)
      File.rename(tmp, "#{entry}/raw")
    end
    if groups && !File.exist?("#{entry}/groups")
      FileUtils.cp_r(@groups_dir, tmp)
      File.rename(tmp, "#{entry}/groups")
    end
  rescue SystemCallError
    FileUtils.rm_rf(tmp) if tmp
  end

  # device_key's text for the device unit in @dev.cpp, and what else these stages depend on. WHAT: a unit or a link's module.
  def image_key(what)
    text = "#{device_key}\n#{what} #{lto? ? 1 : 0} #{File.exist?("#{@dev}.vars.key") ? File.read("#{@dev}.vars.key") : ""}\n"
    if vulkan?
      text << "vulkan\n#{File.file?(vulkan_emit) ? sha_line(vulkan_emit) : "missing\n"}#{env("NFCXX_GLSLC", "glslc")}\n"
    elsif metal?
      text << "metal\n#{File.file?(metal_emit) ? sha_line(metal_emit) : "missing\n"}"
    elsif cpu?
      text << "#{env("NFCXX_CUDA_TARGET")}\n#{File.file?(cpu_emit) ? sha_line(cpu_emit) : "missing\n"}#{cpu_cc.join(" ")}\n#{Open3.capture2e(cpu_cc[0], "--version")[0]}"
      text << %w[nfcxx_kernel.h kernel_rt.h kernel_rt.c].map { |f| sha_line("#{cpu_dir}/#{f}") }.join
    elsif amd?
      arch, clang = amd_tools
      emit = "#{@root}/build/pathb-amdgpu-emit"
      text << "amdgpu #{arch}\n#{File.file?(emit) ? sha_line(emit) : "missing\n"}#{Open3.capture2e(clang, "--version")[0]}"
    end
    Digest::SHA256.hexdigest(text)[0, 40]
  end

  def lto_payload_file = "#{@cu_keep.empty? ? @tmp : @cu_keep}/#{@base}.lto.cu.gz"

  # Writes the section's content, gzip of
  #   nfcxx-lto-cu 2 ID whole|link     (link: the unit has no image)
  #   the settings, NAME=VALUE separated by \x1f
  #   the IR names of the unit's kernels, separated by \x1f
  #   those of its device variables
  #   the device IR, before the passes
  # and returns ID. The ID is made of what the unit is, its host code too, so a rebuild gives the same object.
  def lto_payload(ir, whole, names, vars)
    head = "#{lto_settings.map { |k, v| "#{k}=#{v}" }.join("\x1f")}\n#{names.join("\x1f")}\n#{vars.join("\x1f")}\n"
    id = Digest::SHA256.hexdigest([File.binread(@copy), @defs.join("\x1f"), head, ir].join("\0"))[0, 24]
    text = "nfcxx-lto-cu 2 #{id} #{whole ? "whole" : "link"}\n".b + head.b + ir
    gz = Zlib::GzipWriter.new(StringIO.new(+"".b), Zlib::BEST_SPEED)   # (no name and no time: the same bytes every time)
    gz.mtime = 1
    gz.write(text)
    File.binwrite(lto_payload_file, gz.finish.string)
    id
  end

  public

  # The link's part (scripts/pathb-lto-cuda.rb): the images of the merged module IR for the kernels NAMES and the variables
  # VARS (IR names), in DIR. Returns [the image files, {kernel => index, variable => indexes}], or nil with why in ERR.
  def link_images(ir, names, vars, dir, err)
    setup
    @dev = "#{dir}/device"
    @groups_dir = "#{dir}/groups"
    key = nil
    if cache_dir_set?
      FileUtils.cp(ir, "#{@dev}.cpp")   # what device_key reads
      File.write("#{@dev}.kernels", names.map { |k| "#{k}\n" }.join)
      File.write("#{@dev}.vars.key", vars.join(" "))
      key = image_key("link")
    end
    return nil unless build_image(ir, names, vars, err: err, any: true, key: key)

    images = []
    index = {}
    File.foreach("#{@groups_dir}/groups.txt") do |l|
      file, *kernels = l.split
      next unless file
      kernels.each { |k| index[k] = images.size }
      if vars.any? && !one_image?
        File.binread("#{@groups_dir}/#{file}").scan(/^\.visible \.(?:global|const) \.align \d+ \.b8 ([^\s\[]+)\[/) { |(v)| (index[v] ||= []) << images.size }
      end
      images << "#{@groups_dir}/#{file.delete_suffix(".ptx")}.#{image_ext}"
    end
    vars.each { |v| index[v] = [0] } if one_image?
    [images, index]
  rescue CudaStop
    nil
  end

  private

  # ---- the stages (text and execute)

  # cu_rewrite up to the device image: the host copy, then the device unit (its kernel list is the next phase's fact).
  def prep
    host_copy
    device_unit([])
  end

  def host_copy
    with_span("cuda-rewrite (host copy): #{@base}.cu") do
      group do
        run_cmd("mkdir", "-p", @dir) if @compile && !@exec
        out_to(@copy)
        run_cmd(rewriter, *@incs, *@defs, *@obf, *@rw, *(lto? ? ["--exports"] : []), @src)
      end
    end
  end

  # The device unit. ERR: a failure is not the end (the messages go to that file); returns whether it was written.
  def device_unit(opts, err: nil)
    st = 0
    with_span("cuda-rewrite (device unit): #{@base}.cu") do
      FileUtils.rm_f(vars_file) if @exec
      st = group(soft: !err.nil?, err: err) do
        env1("NFCXX_SM", @sm)
        env1("NFCXX_CUDA_TARGET", env("NFCXX_CUDA_TARGET")) if one_image?
        out_to("#{@dev}.cpp")
        run_cmd(rewriter, *@incs, *@defs, *fast_math_defs, *@ver, *@obf, *@hs, "--device", *opts, "--kernels=#{@dev}.kernels", @src)
      end
    end
    st == 0
  end

  # The device unit's IR, before the passes (ERR: as device_unit's). The block's work is in the stage's span.
  def device_ir(err: nil)
    st = 0
    with_span("pathb-dump --ir (device front end): #{File.basename(@src)}") do
      st = group(fail: front_end_message, fail_status: 2, soft: !err.nil?, err: err) do
        out_to("#{@dev}.ir")
        run_cmd(pathb_dump, "--cuda-device", *nsw_opts, *@defs, *fast_math_defs, *@ver, "--ir", "--freestanding", "#{@dev}.cpp")
      end
      yield if block_given?
    end
    st == 0
  end

  # The device image cache entry of this unit (--cache-dir with the key), or nil. A hit has the IR and the groups.
  def cache_entry
    @cache_entry ||= device_cache_entry
  end

  def cache_hit? = !cache_entry.nil? && exists?("#{cache_entry}/ir")

  # the device image: cu_device_build (or cu_amd_build), with the groups in @groups_dir. A cache hit copies them instead.
  def device_build
    return vulkan_build if vulkan?
    return metal_build if metal?
    return cpu_build if cpu?
    return amd_build if amd?

    group(fail_status: 1) do
      ensure_tool("#{@root}/tools/pathb-ptx-emit", ptx_emit)
      run_cmd("rm", "-rf", @groups_dir)
    end
    @cache_key = device_key if @exec && cache_dir_set? && @cache_key.nil?
    if cache_hit?
      group do
        cp("#{cache_entry}/ir", "#{@dev}.ir")
        cp("-R", "#{cache_entry}/groups", @groups_dir)
      end
      cache_log("== #{@base}.cu device unit\nkey #{@cache_key}\nhit")
      return
    end
    cache_log("== #{@base}.cu device unit\nkey #{@cache_key}\nmiss") if cache_entry

    device_ir { ir_opt("#{@dev}.ir") }
    emit_groups("#{@dev}.ir", @kernels.map { |k| "--kernel=#{k}" })
  end

  # The PTX modules of IR for the kernels KOPTS, in @groups_dir. ERR (-flto): a file for the messages. A unit that calls a
  # function it does not define then returns false, for the link; any other refusal is the build's end, as without it.
  # ANY: every refusal returns false.
  def emit_groups(ir, kopts, err: nil, any: false)
    inl = []
    inl << "--inline=off" if env("NFCXX_INLINE_DEVICE", "1") == "0"
    depth = env("NFCXX_INLINE_DEPTH")
    inl << "--inline-depth=#{depth}" if depth
    # NFCXX_INLINE_SMALL=N: the forms of a callee that still inlines past the depth (pathb-ptx-emit --inline-small; 0: none)
    small = env("NFCXX_INLINE_SMALL")
    inl << "--inline-small=#{small}" if small
    inl << "--promote=off" if promote_slots == "0"
    inl << "--unroll=off" if unroll == "0"
    inl << "--struct-slots=off" if struct_slots == "0"
    inl << "--fmad=on" unless fmad == "0"
    inl << "--fast-math" if fast_math == "1"
    inl << "--checks=off" if device_checks == "0"
    inl << "--check-merge=off" if check_merge == "0"
    inl << "--assume-sink=off" if assume_sink == "0"
    inl << "--hoist-parts=on" if hoist_parts == "1"
    inl << "--dead-frame=off" if dead_frame == "0"
    inl << "--check-prove=off" if check_prove == "0"
    inl << "--check-branch-facts=off" if check_branch_facts == "0"
    inl << "--check-vote=off" if check_vote == "0"
    inl << "--range-fold=off" if range_fold == "0"
    inl << "--nc=off" if read_only_cache == "0"
    st = 0
    with_span(-> { "pathb-ptx-emit --emit: #{File.basename(@src)} (#{groups_on_disk.size} groups)" }) do
      st = group(soft: !err.nil?, err: err) do
        if err
          ensure_tool("#{@root}/tools/pathb-ptx-emit", ptx_emit)
          run_cmd("rm", "-rf", @groups_dir)
        end
        # the functions are compiled by NFCXX_EMIT_JOBS threads (default 4); the text does not depend on the count
        run_cmd(ptx_emit, "--emit", "--sm=#{@sm}", "--f2i=convert", "--int=gpu", *inl, "--jobs=#{env("NFCXX_EMIT_JOBS", default_jobs)}",
                "--groups-dir=#{@groups_dir}",
                "--max-const-bytes=#{env("NFCXX_CUDA_MAX_CONST_BYTES", "65536")}",
                "--max-ptx-lines=#{env("NFCXX_CUDA_MAX_PTX_LINES", "1000000")}", *group_lines, *kopts, ir)
      end
    end
    emitted?(st, err, any)
  end

  def front_end_message
    "nfcxx: #{@src}: device code: the front end refused it (see above; needs scripts/setup-pathb.sh)"
  end

  # the groups' cubins (ptxas, NFCXX_CUDA_JIT=0), the store of a miss in the device image cache, then the embedding of the
  # images into the copy (cu_rewrite's last step, appended with >>)
  def finish
    return if one_image?

    unless cache_hit?
      assemble_groups
      cache_store if cache_entry
    end
    with_span("pathb-ptx-emit --embed: #{File.basename(@src)}") do
      group do
        app_to(@copy)
        run_cmd(ptx_emit, "--embed", "--groups=#{@groups_dir}", "--ext=#{@ext}", "#{@dev}.ir", "#{@dev}.kernels",
                "#{@dev}.kernels.addr")
      end
    end
  end

  # the cubins of the groups (NFCXX_CUDA_JIT=0; the driver's JIT takes the PTX itself)
  def assemble_groups(err: nil)
    return unless @ext == "cubin"

    names = @exec ? busiest_first(groups_on_disk) : @groups
    with_span("ptxas: #{File.basename(@src)}") do
      # one plan: the runner runs the ptxas lines after JOBS N at a time (scripts/nfcxx-run.rb run_jobs), and reports a
      # failure of any of them as 123 (the bash's xargs -P)
      status = group(soft: true, err: err) do
        emit_line("JOBS", [env("NFCXX_PTXAS_JOBS", default_jobs)])
        names.each do |g|
          # through scripts/ptxas-occupancy.rb (NFCXX_CUDA_OCCUPANCY=0: ptxas alone)
          pre = occupancy == "1" ? [env("RUBY", "ruby"), "#{@root}/scripts/ptxas-occupancy.rb"] : []
          run_cmd(*pre, @ptxas, "-arch=sm_#{@sm}", "#{@groups_dir}/#{g}", "-o", "#{@groups_dir}/#{g.sub(/\.ptx\z/, "")}.cubin")
        end
      end
      raise CudaStop.new(status) unless status.zero?
    end
  end

  def promote_slots = @promote || env("NFCXX_PROMOTE_SLOTS", "1")
  def unroll = @unroll || env("NFCXX_UNROLL", "1")
  # NFCXX_CUDA_FMAD=0: no contraction of a multiply and an add into an fma (nvcc's -fmad=false); on by default, as nvcc
  def fmad = env("NFCXX_CUDA_FMAD", "1")
  # NFCXX_CUDA_FAST_MATH=1: nvcc's -use_fast_math (scripts/nfcxx-cuda sets it for that flag)
  def fast_math = env("NFCXX_CUDA_FAST_MATH", "0")
  # NFCXX_CUDA_CHECKS=0: no null-pointer and array-bounds traps in device code (as nvcc's); on by default
  def device_checks = env("NFCXX_CUDA_CHECKS", "1")
  # NFCXX_CUDA_CHECK_MERGE=0: each check traps where it is. On by default: the checks of a run of loads and arithmetic
  # share one trap before the run's next store, call or branch (pathb-ptx-emit --check-merge), so the loads issue together
  def check_merge = env("NFCXX_CUDA_CHECK_MERGE", "1")
  # NFCXX_CUDA_ASSUME_SINK=0: a __builtin_assume's trap stays where the assume is. On by default: with the check merging, it
  # is placed at the end of the straight code after it, so the loads there issue before it (pathb-ptx-emit --assume-sink)
  def assume_sink = env("NFCXX_CUDA_ASSUME_SINK", "1")
  # NFCXX_CUDA_HOIST_PARTS=1: an element address's 64-bit parts made inside an if move up before the if when their
  # operands are the same there, and the next if's address reuses them (pathb-ptx-emit --hoist-parts; a pointer read
  # from a slot in registers is that register while no store changes it). Off by default: flash_attn_ext_vec's SASS gets
  # smaller but the kernel slower (docs/notes/gpu.md)
  def hoist_parts = env("NFCXX_CUDA_HOIST_PARTS", "0")
  # NFCXX_CUDA_DEAD_FRAME=0: a function keeps its local depot when nothing reads it. On by default: a frame whose pointer
  # only feeds dead address computations (slots of inlined helpers that all became registers) goes, with those lines;
  # ptxas drops the dead adds but keeps the stack (pathb-ptx-emit --dead-frame)
  def dead_frame = env("NFCXX_CUDA_DEAD_FRAME", "1")
  # NFCXX_CUDA_CHECK_PROVE=0: every check stays. On by default: a check that a range analysis of the function's registers
  # shows can never fail is dropped, the ranges bounded by .maxntid and by the __builtin_assume checks (pathb-ptx-emit
  # --check-prove, tools/pathb-ptx-emit/check_prove.cpp)
  def check_prove = env("NFCXX_CUDA_CHECK_PROVE", "1")
  # NFCXX_CUDA_CHECK_BRANCH_FACTS=0: the check prover uses no branch conditions. On by default: a check in a block entered
  # from one branch uses what the branch's test says of its registers (`if (tid < D) ... KQ[... + tid]`) where no write of
  # them lies between (pathb-ptx-emit --check-branch-facts)
  def check_branch_facts = env("NFCXX_CUDA_CHECK_BRANCH_FACTS", "1")
  # NFCXX_CUDA_CHECK_VOTE=0: every check that stays traps in its own thread. On by default: one after a barrier (or the
  # kernel's entry) in straight code outside loops, with a shuffle after it, traps the warp when any thread fails
  # (activemask, vote.sync.any), so ptxas does not guard the later shuffles with divergence tests (pathb-ptx-emit --check-vote)
  def check_vote = env("NFCXX_CUDA_CHECK_VOTE", "1")
  # NFCXX_CUDA_RANGE_FOLD=0: no folding by value ranges. On by default: an integer instruction the range analysis shows
  # always gives one value becomes a mov of it (the sign fixup of a signed tid / 2; pathb-ptx-emit --range-fold)
  def range_fold = env("NFCXX_CUDA_RANGE_FOLD", "1")
  # NFCXX_CUDA_NC=0: loads through a kernel's `const T *__restrict__` parameters are plain ld.global, not ld.global.nc (the
  # read-only data cache, as nvcc's); on by default
  def read_only_cache = env("NFCXX_CUDA_NC", "1")
  # NFCXX_CUDA_UNSWITCH=0: no loop unswitching in the IR passes (pathb-ir-opt.rb --unswitch: a loop that tests a local the
  # loop never writes, as llama.cpp's mul_mat_vec_q tests use_gate, becomes a copy for each outcome); on by default
  def unswitch = env("NFCXX_CUDA_UNSWITCH", "1")
  # the workers of the emitter and of ptxas when NFCXX_EMIT_JOBS / NFCXX_PTXAS_JOBS are unset: the processors (NFCXX_NPROC,
  # else the machine's), at most 16
  # NFCXX_CUDA_GROUP_LINES=N: the lines after which a PTX module takes no more kernels (pathb-ptx-emit --group-lines; its
  # default is 250000)
  def group_lines = (v = env("NFCXX_CUDA_GROUP_LINES")) ? ["--group-lines=#{v}"] : []
  def default_jobs = [[(env("NFCXX_NPROC") || Etc.nprocessors).to_i, 1].max, 16].min.to_s
  # NFCXX_CUDA_RUNTIME_UNROLL=0: no unrolling of loops without a constant trip count (pathb-ir-opt.rb --runtime-unroll: a
  # small innermost loop runs two trips per round where two are left, so their loads issue together); on by default
  def runtime_unroll = env("NFCXX_CUDA_RUNTIME_UNROLL", "1")
  # NFCXX_CUDA_NSW=0: signed integer arithmetic in device code wraps, as host code's does. On by default: signed + - * that
  # C++ leaves undefined on overflow (int and wider, not after a conversion from an unsigned type) are marked in the IR
  # (pathb-dump --nsw: nadd, nsub, nmul), and pathb-ptx-emit computes the element addresses they index in 64 bits (an int
  # index plus a constant becomes a load offset, (i + c) * n a 64-bit row base plus c * n), as nvcc assumes too. nvcc has
  # no -fwrapv for device code. The PTX path only: the AMD path's IR is not marked.
  def nsw = env("NFCXX_CUDA_NSW", "1")
  # NFCXX_CUDA_OCCUPANCY=0: ptxas alone. On by default: a kernel with __launch_bounds__ whose register count misses one
  # more block per SM by one allocation step (8 registers a thread) is compiled again with that cap, kept when nothing
  # spills (scripts/ptxas-occupancy.rb)
  def occupancy = env("NFCXX_CUDA_OCCUPANCY", "1")
  def nsw_opts = nsw == "1" && !one_image? ? ["--nsw"] : []
  # the device pass's macro of -use_fast_math, as nvcc defines it: the prelude's sinf and cosf are then approximate
  # the device unit's macros of the options and the target (__NFCXX_METAL__: cuda-rewrite's sinf and cosf without double)
  def fast_math_defs = [("-D__USE_FAST_MATH__" if fast_math == "1"), ("-D__NFCXX_METAL__" if metal?), ("-D__NFCXX_CPU__" if cpu?)].compact
  def struct_slots = @struct_slots || env("NFCXX_STRUCT_SLOTS", "1")

  # ir_opt_device: the IR passes on the device IR in place; NFCXX_KEEP_DEVICE_IR keeps copies before (.pre) and after (.post).
  def ir_opt(ir, err: nil, roots: "#{@dev}.kernels")
    v = @ir_opt || "inline,sroa"
    return if v.empty? || v == "off"

    keep = env("NFCXX_KEEP_DEVICE_IR")
    group { cp(ir, "#{keep}.pre") } if keep
    opts = v.split(",").reject(&:empty?).map { |p| "--#{p}" }
    opts << "--device-module"   # the device unit is a whole program: a kernel instance its wrapper calls is inlined
    opts << "--unswitch" unless unswitch == "0"
    opts << "--runtime-unroll" unless runtime_unroll == "0"
    # the kernels are the roots: a function they do not reach is dropped before the passes spend their time on it (most of
    # an mmq instance's IR: the other types' template instances, which a folded dispatch table named)
    opts << "--kernel-roots=#{roots}"
    group(fail: "nfcxx: the IR passes failed on #{ir} (--ir-opt=off turns them off)", fail_status: 2, err: err) do
      out_to("#{ir}.opt")
      # pathb-ir-opt.rb with its scalar replacement on forked workers (NFCXX_IR_OPT_JOBS, default the processors up to 16)
      run_cmd(env("RUBY", "ruby"), "#{@root}/scripts/pathb-ir-opt-par.rb", *opts, ir)
      run_cmd("mv", "#{ir}.opt", ir)
    end
    group { cp(ir, "#{keep}.post") } if keep
  end

  def vulkan_emit = "#{@root}/build/pathb-vulkan-emit"

  def vulkan_opts = [*("--fast-math" if fast_math == "1"), *("--fmad=off" if fmad == "0")]

  # the tool, and the runtime that the program links with (-lnfcxx_cudart_vk, docs/notes/cuda-vulkan.md)
  def vulkan_tools
    ensure_tool("#{@root}/tools/pathb-vulkan-emit", vulkan_emit)
    ensure_tool("#{@root}/lib/vulkan", "#{@root}/build/libnfcxx_cudart_vk.so")
  end

  # NFCXX_CUDA_TARGET=vulkan: the same device IR, then pathb-vulkan-emit, which runs glslc, and the embed.
  def vulkan_build
    group(fail_status: 1) { vulkan_tools }
    group(fail: front_end_message, fail_status: 2) do
      out_to("#{@dev}.ir")
      run_cmd(pathb_dump, "--cuda-device", *@defs, *fast_math_defs, *@ver, "--ir", "--freestanding", "#{@dev}.cpp")
    end
    ir_opt("#{@dev}.ir")
    group { run_cmd(vulkan_emit, *vulkan_opts, *@kernels.map { |k| "--kernel=#{k}" }, "--out=#{@dev}.shaders", "--image=#{@dev}.nvk", "#{@dev}.ir") }
    group do
      app_to(@copy)
      run_cmd(ptx_emit, "--embed", "#{@dev}.nvk", "#{@dev}.ir", "#{@dev}.kernels", "#{@dev}.kernels.addr")
    end
  end

  # The image of IR (build_image), as the one group of @groups_dir. Returns false as emit_groups does.
  def vulkan_image(ir, names, opts, err: nil, any: false)
    st = group(soft: true, err: err) do
      vulkan_tools
      run_cmd("mkdir", "-p", @groups_dir)
      run_cmd(vulkan_emit, *vulkan_opts, *opts, "--out=#{@dev}.shaders", "--image=#{@groups_dir}/g0000.nvk", ir)
    end
    File.write("#{@groups_dir}/groups.txt", "g0000.ptx #{names.join(" ")}\n") if st == 0
    emitted?(st, err, any)
  end

  def metal_emit = "#{@root}/build/pathb-metal-emit"

  # the tool, and the runtime that the program links with (-lnfcxx_cudart_mtl, docs/notes/cuda-metal.md)
  def metal_tools
    ensure_tool("#{@root}/tools/pathb-metal-emit", metal_emit)
    ensure_tool("#{@root}/tools/pathb-ptx-emit", ptx_emit)   # the embed
    ensure_tool("#{@root}/lib/metal", "#{@root}/build/libnfcxx_cudart_mtl.dylib")
  end

  # NFCXX_CUDA_TARGET=metal: the same device IR, then pathb-metal-emit, and the embed. Metal compiles the source at run time.
  def metal_build
    group(fail_status: 1) { metal_tools }
    group(fail: front_end_message, fail_status: 2) do
      out_to("#{@dev}.ir")
      run_cmd(pathb_dump, "--cuda-device", *@defs, *fast_math_defs, *@ver, "--ir", "--freestanding", "#{@dev}.cpp")
    end
    ir_opt("#{@dev}.ir")
    group { run_cmd(metal_emit, *vulkan_opts, *@kernels.map { |k| "--kernel=#{k}" }, "--image=#{@dev}.nmt", "#{@dev}.ir") }
    group do
      app_to(@copy)
      run_cmd(ptx_emit, "--embed", "#{@dev}.nmt", "#{@dev}.ir", "#{@dev}.kernels", "#{@dev}.kernels.addr")
    end
  end

  # The image of IR (build_image), as the one group of @groups_dir. Returns false as emit_groups does.
  def metal_image(ir, names, opts, err: nil, any: false)
    st = group(soft: true, err: err) do
      metal_tools
      run_cmd("mkdir", "-p", @groups_dir)
      run_cmd(metal_emit, *vulkan_opts, *opts, "--image=#{@groups_dir}/g0000.nmt", ir)
    end
    File.write("#{@groups_dir}/groups.txt", "g0000.ptx #{names.join(" ")}\n") if st == 0
    emitted?(st, err, any)
  end

  def cpu_emit = "#{@root}/build/pathb-c-emit"
  def cpu_dir = "#{@root}/lib/cuda/cpu"

  # The C compiler of the kernels and its options. NFCXX_CPU_CC (default cc) for this processor; NFCXX_HEXAGON_CC (default
  # hexagon-clang, or the one of HEXAGON_TOOLCHAIN) with NFCXX_HEXAGON_ARCH (default v68) for a DSP. A product and a sum may
  # be fused, as nvcc does it, unless NFCXX_CUDA_FMAD=0 asks for a rounding each.
  def cpu_cc
    # -fno-math-errno: a fused product and sum, a square root and the like are instructions where the processor has them
    common = ["-std=gnu11", "-O2", "-fwrapv", "-fno-strict-aliasing", "-fno-math-errno", "-fPIC", "-fvisibility=hidden", "-w", "-I#{cpu_dir}",
              fmad == "1" ? "-ffp-contract=fast" : "-ffp-contract=off"]
    if hexagon?
      tc = env("HEXAGON_TOOLCHAIN")
      [env("NFCXX_HEXAGON_CC", tc ? "#{tc}/bin/hexagon-clang" : "hexagon-clang"), "-m#{env("NFCXX_HEXAGON_ARCH", "v68")}", "-G0", *common]
    else
      [env("NFCXX_CPU_CC", "cc"), *common, *native_half]
    end
  end

  # The processor's own conversion of halves (x86: F16C, which the kernels then need where they run; AArch64 has it always).
  # NFCXX_CPU_NATIVE_HALF=1 asks for it, 0 for the conversion in software; the default is what this processor has.
  def native_half
    x86 = RbConfig::CONFIG["host_cpu"] =~ /\A(x86_64|amd64)\z/
    case env("NFCXX_CPU_NATIVE_HALF", "auto")
    when "0" then ["-DNFC_NATIVE_HALF=0"]
    when "1" then x86 ? ["-mf16c"] : []
    else x86 && (File.read("/proc/cpuinfo") rescue "") =~ /^flags\s*:.*\bf16c\b/ ? ["-mf16c"] : []
    end
  end

  def cpu_arch = hexagon? ? "hexagon" : RbConfig::CONFIG["host_cpu"].sub(/\Aarm64\z/, "aarch64")

  # the tool, and the runtime that the program links with (-lnfcxx_cudart_cpu, docs/notes/cuda-cpu.md)
  def cpu_tools
    ensure_tool("#{@root}/tools/pathb-c-emit", cpu_emit)
    ensure_tool("#{@root}/tools/pathb-ptx-emit", ptx_emit)   # the embed
    ensure_tool(cpu_dir, "#{@root}/build/libnfcxx_cudart_cpu.so")
  end

  # the image IMAGE of the IR: pathb-c-emit's C, a file for each kernel so that they compile at the same time (NFCXX_CPU_CC_JOBS
  # of them, default 8), with the scheduler a shared object (for a DSP an object, which the runtime links), and packed
  def cpu_image_cmds(ir, opts, image)
    c = "#{@dev}.kernels.c"
    half = env("NFCXX_CPU_HALF_FLOATS", "1") == "0" ? ["--half-bits"] : []   # 0: an operation on halves takes and gives bits only
    run_cmd(cpu_emit, "--header=#{cpu_dir}/nfcxx_kernel.h", "--parts", *half, *opts, "--out=#{c}", ir)
    run_cmd("bash", "-c", 'xargs -P "$1" -I{} "${@:3}" -c {} -o {}.o < "$2"', "bash", env("NFCXX_CPU_CC_JOBS", "8"), "#{c}.parts", *cpu_cc)
    if hexagon?   # an object: the runtime links the program's modules with the DSP's side of it (lib/cuda/cpu/hexagon)
      run_cmd(*cpu_cc, "-DNFC_TABLE=static", "-c", c, "-o", "#{c}.o")
      run_cmd(cpu_cc[0], "-m#{env("NFCXX_HEXAGON_ARCH", "v68")}", "-nostdlib", "-r", "#{c}.o", "@#{c}.objs", "-o", "#{@dev}.kernels.so")
    else
      run_cmd(*cpu_cc, "-shared", c, "@#{c}.objs", "#{cpu_dir}/kernel_rt.c", "-o", "#{@dev}.kernels.so", "-lm")
    end
    run_cmd(cpu_emit, "--pack=#{image}", "--arch=#{cpu_arch}", "#{@dev}.kernels.so")
  end

  # NFCXX_CUDA_TARGET=cpu or hexagon: the same device IR, then pathb-c-emit, a C compiler, and the embed.
  def cpu_build
    group(fail_status: 1) { cpu_tools }
    group(fail: front_end_message, fail_status: 2) do
      out_to("#{@dev}.ir")
      run_cmd(pathb_dump, "--cuda-device", *@defs, *fast_math_defs, *@ver, "--ir", "--freestanding", "#{@dev}.cpp")
    end
    ir_opt("#{@dev}.ir")
    group { cpu_image_cmds("#{@dev}.ir", @kernels.map { |k| "--kernel=#{k}" }, "#{@dev}.nck") }
    group do
      app_to(@copy)
      run_cmd(ptx_emit, "--embed", "#{@dev}.nck", "#{@dev}.ir", "#{@dev}.kernels", "#{@dev}.kernels.addr")
    end
  end

  # The image of IR (build_image), as the one group of @groups_dir. Returns false as emit_groups does.
  def cpu_image(ir, names, opts, err: nil, any: false)
    st = group(soft: true, err: err) do
      cpu_tools
      run_cmd("mkdir", "-p", @groups_dir)
      cpu_image_cmds(ir, opts, "#{@groups_dir}/g0000.nck")
    end
    File.write("#{@groups_dir}/groups.txt", "g0000.ptx #{names.join(" ")}\n") if st == 0
    emitted?(st, err, any)
  end

  # cu_amd_build: the same device IR, then pathb-amdgpu-emit, clang for the amdgcn target and the embed.
  def amd_build
    arch, clang = amd_tools
    amd_emit = "#{@root}/build/pathb-amdgpu-emit"
    group(fail_status: 1) { ensure_tool("#{@root}/tools/pathb-amdgpu-emit", amd_emit) }
    group(fail: front_end_message, fail_status: 2) do
      out_to("#{@dev}.ir")
      run_cmd(pathb_dump, "--cuda-device", *@defs, *fast_math_defs, *@ver, "--ir", "--freestanding", "#{@dev}.cpp")
    end
    ir_opt("#{@dev}.ir")
    kopts = @kernels.map { |k| "--kernel=#{k}" }
    group do
      out_to("#{@dev}.ll")
      run_cmd(amd_emit, *kopts, "#{@dev}.ir")
    end
    group do
      run_cmd(clang, "-target", "amdgcn-amd-amdhsa", "-mcpu=#{arch}", "-O2", "-nogpulib", "#{@dev}.ll", "-o", "#{@dev}.hsaco")
    end
    group do
      app_to(@copy)
      run_cmd(ptx_emit, "--embed", "#{@dev}.hsaco", "#{@dev}.ir", "#{@dev}.kernels", "#{@dev}.kernels.addr")
    end
  end

  # The hsaco of IR (build_image), as the one group of @groups_dir. Returns false as emit_groups does.
  def amd_image(ir, names, opts, err: nil, any: false)
    arch, clang = amd_tools
    amd_emit = "#{@root}/build/pathb-amdgpu-emit"
    st = group(soft: true, err: err) do
      ensure_tool("#{@root}/tools/pathb-amdgpu-emit", amd_emit)
      run_cmd("rm", "-rf", @groups_dir)
      run_cmd("mkdir", "-p", @groups_dir)
      out_to("#{@groups_dir}/g0000.ll")
      run_cmd(amd_emit, *opts, ir)
      run_cmd(clang, "-target", "amdgcn-amd-amdhsa", "-mcpu=#{arch}", "-O2", "-nogpulib", "#{@groups_dir}/g0000.ll",
              "-o", "#{@groups_dir}/g0000.hsaco")
    end
    File.write("#{@groups_dir}/groups.txt", "g0000.ptx #{names.join(" ")}\n") if st == 0
    emitted?(st, err, any)
  end

  # ST: an emitter's status, its messages in the file ERR (see emit_groups)
  def emitted?(st, err, any)
    return true if st == 0

    text = err ? File.read(err) : ""
    unless any || (lto? && text.match?(/^refused: .*not a function of this module/))
      $stderr.write(text)
      raise CudaStop.new(st)
    end
    false
  end

  # the architecture and the clang of cu_amd_build (scripts/amdgpu-env.rb finds them; NFCXX_AMDGPU_ARCH and NFCXX_AMDGPU_CLANG
  # override). Text mode cannot plan without them (unported); execute stops with the bash's message.
  def amd_tools
    if @exec
      arch = AmdgpuEnv.arch(@env) or exec_fail(2, "nfcxx: #{@src}: NFCXX_CUDA_TARGET=amdgpu: no AMD GPU found (set NFCXX_AMDGPU_ARCH, e.g. gfx1151)")
      clang = AmdgpuEnv.clang(@env) or exec_fail(2, "nfcxx: #{@src}: NFCXX_CUDA_TARGET=amdgpu: no clang with the amdgcn target (set NFCXX_AMDGPU_CLANG)")
      return [arch, clang]
    end
    arch = env("NFCXX_AMDGPU_ARCH") or
      raise CudaUnported, "the AMD GPU's architecture (scripts/amdgpu-env.rb finds it in KFD; NFCXX_AMDGPU_ARCH overrides)"
    clang = env("NFCXX_AMDGPU_CLANG") or
      raise CudaUnported, "the amdgcn clang (scripts/amdgpu-env.rb searches for it; NFCXX_AMDGPU_CLANG overrides)"
    [arch, clang]
  end

  def cache_dir_set? = !(@cache_dir.nil? || @cache_dir.empty?)

  def device_cache_entry
    return nil unless cache_dir_set?
    raise CudaUnported, "the device image cache key (cu_device_key; the port takes it as --cache-key=)" if @cache_key.nil?

    "#{@cache_dir}/cu-device/#{@cache_key}"
  end

  # The store of a miss: a whole entry appears at once (a rename), so a partial copy is never a hit. A failure is a miss
  # next time, not a failed build (the bash's `|| true` and its chain).
  def cache_store
    ctmp = "#{cache_entry}.tmp.#{@exec ? @bash_pid : "PID"}"
    group(soft: true) do
      run_cmd("mkdir", "-p", ctmp)
      cp("#{@dev}.ir", "#{ctmp}/ir")
      cp("-R", @groups_dir, "#{ctmp}/groups")
      run_cmd("mv", ctmp, cache_entry) unless exists?(cache_entry)
    end
    group(soft: true) { run_cmd("rm", "-rf", ctmp) }
  end

  # cu_device_key: the device image cache key of this unit (the bash's text, hashed the same way)
  def device_key
    text = +"nfcxx-cu-device-1\nsm #{@sm} ext #{@ext}\nopts:"
    # printf ' %q' "$@": with no argument the format is printed once with an empty one (" ''")
    args = @defs + @ver
    (args.empty? ? [""] : args).each { |a| text << " " << bash_quote(a) }
    text << "\nconst #{env("NFCXX_CUDA_MAX_CONST_BYTES", "65536")} lines #{env("NFCXX_CUDA_MAX_PTX_LINES", "1000000")}\n"
    text << "inline #{env("NFCXX_INLINE_DEVICE", "1")}\n"
    text << "inline-depth #{env("NFCXX_INLINE_DEPTH")}\n" if env("NFCXX_INLINE_DEPTH")
    text << "inline-small #{env("NFCXX_INLINE_SMALL")}\n" if env("NFCXX_INLINE_SMALL")
    text << "promote #{promote_slots}\n" << "unroll #{unroll}\n" << "struct-slots #{struct_slots}\n"
    text << "fmad #{fmad} fast-math #{fast_math} checks #{device_checks}\n"
    text << "nc #{read_only_cache}\n" unless read_only_cache == "1"   # the default keeps the pinned keys
    text << "unswitch #{unswitch}\n" unless unswitch == "1"
    text << "group-lines #{env("NFCXX_CUDA_GROUP_LINES")}\n" if env("NFCXX_CUDA_GROUP_LINES")
    text << "runtime-unroll #{runtime_unroll}\n" unless runtime_unroll == "1"
    text << "check-merge #{check_merge}\n" unless check_merge == "1"
    text << "assume-sink #{assume_sink}\n" unless assume_sink == "1"
    text << "hoist-parts #{hoist_parts}\n" unless hoist_parts == "0"
    text << "dead-frame #{dead_frame}\n" unless dead_frame == "1"
    text << "check-prove #{check_prove}\n" unless check_prove == "1"
    text << "check-branch-facts #{check_branch_facts}\n" unless check_branch_facts == "1"
    text << "check-vote #{check_vote}\n" unless check_vote == "1"
    text << "range-fold #{range_fold}\n" unless range_fold == "1"
    text << "nsw #{nsw}\n" unless nsw == "1"
    text << (occupancy == "1" ? sha_line(File.join(@root, "scripts", "ptxas-occupancy.rb")) : "occupancy #{occupancy}\n")
    text << (@ir_opt.nil? ? "ir-opt inline,sroa\n" : "ir-opt #{@ir_opt}\n")
    text << sha_line(File.join(@root, "scripts", "pathb-ir-opt.rb"))
    text << sha_line("#{@dev}.cpp") << sha_line("#{@dev}.kernels")
    text << sha_line(pathb_dump) << sha_line(File.join(@root, "scripts", "host-sys.rb"))
    [env("PATHB_CPFE") || "#{@root}/build/pathb/cmake/bin/cpfe", ptx_emit].each do |f|
      text << (File.file?(f) ? sha_line(f) : "missing #{f}\n")
    end
    text << digest_line(pathb_base_files.map { |f| File.binread(f) }.join)
    text << ptxas_version_line if @ext == "cubin"
    Digest::SHA256.hexdigest(text)[0, 40]
  end

  # cache_sha < FILE: the hash line of sha256sum (empty when FILE does not exist, as the bash's redirection fails)
  def sha_line(path)
    return "" unless File.file?(path)

    digest_line(File.binread(path))
  end

  def digest_line(data) = "#{Digest::SHA256.hexdigest(data)}  -\n"

  # the regular files of PATHB_BASE (find -maxdepth 1 -type f, sorted), which the key hashes together
  def pathb_base_files
    base = env("PATHB_BASE") || "#{@root}/build/pathb/edg-base"
    return [] unless Dir.exist?(base)

    Dir.children(base).map { |n| File.join(base, n) }
       .select { |p| File.file?(p) && !File.symlink?(p) }.sort
  end

  # the last line of the ptxas version (2>&1 | tail -1); nothing when ptxas prints nothing
  def ptxas_version_line
    out = begin
      Open3.capture2e(@ptxas, "--version")[0]
    rescue SystemCallError
      ""
    end
    out.lines.last.to_s
  end

  def groups_on_disk
    return [] unless Dir.exist?(@groups_dir)

    Dir.children(@groups_dir).select { |f| f.start_with?("g") && f.end_with?(".ptx") }.sort
  end

  # --execute: the groups in the order ptxas takes them, most kernels first (the emitter's groups.txt lists each group's
  # kernels; the groups have about the same number of PTX lines, and ptxas takes longer over more kernels), so the slowest
  # do not start last. The cubins are the same in any order.
  def busiest_first(names)
    index = "#{@groups_dir}/groups.txt"
    return names unless File.file?(index)

    count = {}
    File.foreach(index) do |l|
      w = l.split
      count[w[0]] = w.size - 1 unless w.empty?
    end
    names.each_with_index.sort_by { |g, i| [-(count[g] || 0), i] }.map(&:first)
  end

  def obfuscate_opts
    return [] unless @obfuscate || env("NFCXX_OBFUSCATE_KERNELS", "0") != "0"

    @seed ||= env("NFCXX_OBFUSCATE_SEED") || SecureRandom.hex(16)
    ["--obfuscate=#{@seed}"]
  end

  # The version macros of the device pass, from the first include directory (the -I ones, then CUDA_HOME's) that has a
  # cuda_runtime_api.h. A -D or -U of the same name on the command line wins.
  def version_opts(incs, defs)
    out = []
    dirs = incs.map { |f| f[2..] } + ["#{env("CUDA_HOME") || "/usr/local/cuda"}/include"]
    dirs.each do |d|
      next unless exists?("#{d}/cuda_runtime_api.h")

      [["CUDART_VERSION", "cuda_runtime_api.h"], ["CUDA_VERSION", "cuda.h"]].each do |name, file|
        next if defs.any? { |f| f == "-D#{name}" || f.start_with?("-D#{name}=") || f == "-U#{name}" }

        v = version_of("#{d}/#{file}", name)
        out << "-D#{name}=#{v}" if v
      end
      break
    end
    out
  end

  def version_of(path, name)
    return nil unless exists?(path)

    File.foreach(path) do |line|
      m = line.match(/\A#define #{name} +([0-9]+)/)
      return m[1] if m
    end
    nil
  end
end

def parse_options(argv)
  o = { env: {}, files: [], dirs: [], cflags: [], kernels: [], groups: [], compile: false, live: false, tabs: false,
        phase: :all, obfuscate: false, promote: nil, unroll: nil, struct_slots: nil,
        out: nil, ir_opt: nil, cache_dir: nil, cache_key: nil, root: nil, tmp: nil, src: nil,
        execute: false, copy: nil, keep_dir: nil, trace_unit: nil, bash_pid: nil, cache_log: nil }
  argv.each do |a|
    case a
    when /\A--root=(.*)\z/m then o[:root] = $1
    when /\A--tmp=(.*)\z/m then o[:tmp] = $1
    when /\A--nfcxx-env=([^=]*)=(.*)\z/m then o[:env][$1] = $2
    when /\A--nfcxx-file=(.*)\z/m then o[:files] << $1
    when /\A--nfcxx-dir=(.*)\z/m then o[:dirs] << $1
    when /\A--cflag=(.*)\z/m then o[:cflags] << $1
    when /\A--kernel=(.*)\z/m then o[:kernels] << $1
    when /\A--group=(.*)\z/m then o[:groups] << $1
    when "--compile" then o[:compile] = true
    when "--live" then o[:live] = true
    when "--tabs" then o[:tabs] = true
    when "--execute" then o[:execute] = true
    when "--key" then o[:key] = true
    when "--obfuscate-kernels" then o[:obfuscate] = true
    when /\A--phase=(.*)\z/ then o[:phase] = $1.to_sym
    when /\A--promote-slots=(.*)\z/m then o[:promote] = $1
    when /\A--unroll=(.*)\z/m then o[:unroll] = $1
    when /\A--struct-slots=(.*)\z/m then o[:struct_slots] = $1
    when /\A--out=(.*)\z/m then o[:out] = $1
    when /\A--ir-opt=(.*)\z/m then o[:ir_opt] = $1
    when /\A--cache-dir=(.*)\z/m then o[:cache_dir] = $1
    when /\A--cache-key=(.*)\z/m then o[:cache_key] = $1
    when /\A--copy=(.*)\z/m then o[:copy] = $1
    when /\A--keep-dir=(.*)\z/m then o[:keep_dir] = $1
    when /\A--trace-unit=(.*)\z/m then o[:trace_unit] = $1
    when /\A--bash-pid=(.*)\z/m then o[:bash_pid] = $1.to_i
    when /\A--cache-log=(.*)\z/m then o[:cache_log] = $1
    when /\A--/ then raise CudaRefused, "unknown option #{a}"
    else
      raise CudaRefused, "one .cu input" if o[:src]

      o[:src] = a
    end
  end
  raise CudaRefused, "no .cu input" unless o[:src]
  raise CudaRefused, "--root and --tmp are required" unless o[:root] && o[:tmp]

  o
end

def plan_for(o)
  if o[:execute]
    # the driver's environment is the bash's (its exports); --nfcxx-env adds to it
    env = ENV.to_h.merge(o[:env])
    if (sm = detected_sm(env))
      env = env.merge("NFCXX_SM" => sm)
    end
    return CudaDevicePlan.new(o.merge(env: env, live: true, tabs: true, exec: true, append_src_dir: false))
  end
  if o[:key]
    # the key of the flags as given (no -I of the source's directory: the test passes the flags of cu_device_key)
    return CudaDevicePlan.new(o.merge(env: o[:env], live: true, append_src_dir: false))
  end
  CudaDevicePlan.new(o.merge(env: o[:env], live: o[:live]))
end

if $PROGRAM_NAME == __FILE__
  begin
    # --cu-run KEY=VALUE...: cu_prepare's state (cu_state_groups), its loop (--cu-prepare) and its apply (nfcxx-cu-apply.rb plan
    # kind=cu) in one process; the statements the driver evals are printed
    if ARGV[0] == "--cu-run"
      opts = ARGV.drop(1).to_h { |kv| kv.split("=", 2) }
      begin
        groups = cu_state_groups(opts)
        result, status = cu_prepare_run(groups)
      rescue ArgumentError, CuCopiesFailed => e
        $stderr.puts(e.message.start_with?("realpath") ? e.message : "nfcxx-cuda-device: #{e.message}")
        exit 2
      end
      exit status unless status == 0
      reply = StringIO.new
      DriverState.write_groups(reply, result)
      DriverState.write_end(reply)
      puts NfcxxCuApply.plan(opts.merge("kind" => "cu"), reply.string)
      exit 0
    end
    if ARGV[0] == "--cu-prepare"
      begin
        groups = DriverState.read_groups($stdin.binmode.read)
        result, status = cu_prepare_run(groups)
      rescue ArgumentError, CuCopiesFailed => e
        $stderr.puts(e.message.start_with?("realpath") ? e.message : "nfcxx-cuda-device: #{e.message}")
        exit 2
      end
      exit status unless status == 0
      DriverState.write_groups($stdout, result)
      DriverState.write_end($stdout)
      exit 0
    end
    if ARGV[0] == "--rewrite-argv"
      begin
        groups = DriverState.read_groups($stdin.binmode.read)
      rescue ArgumentError => e
        $stderr.puts "nfcxx-cuda-device: #{e.message}"
        exit 2
      end
      DriverState.write_groups($stdout, [["argv", rewrite_argv(groups)]])
      DriverState.write_end($stdout)
      exit 0
    end
    if ARGV[0] == "--cu-copies"
      begin
        sdirs, copies = cu_copies(ARGV[1], ARGV[2..])
      rescue CuCopiesFailed => e
        warn e.message
        exit 1
      end
      DriverState.write_groups($stdout, [["sdirs", sdirs], ["copies", copies]])
      DriverState.write_end($stdout)
      exit 0
    end
    if ARGV.size == 1 && ARGV[0].start_with?("--cu-dir=")
      puts cu_dir(ARGV[0].delete_prefix("--cu-dir="))
      exit 0
    end
    o = parse_options(ARGV)
    if o[:execute]
      exit plan_for(o).execute
    end
    if o[:key]
      puts plan_for(o).key_only
      exit 0
    end
    puts plan_for(o).run
  rescue CudaUnported => e
    $stderr.puts "unported: #{e.message}"
    exit 3
  rescue CudaRefused => e
    $stderr.puts "nfcxx: #{e.message}"
    exit 2
  end
end
