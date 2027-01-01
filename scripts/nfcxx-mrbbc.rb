# The driver's compiled helpers: some of its Ruby pieces also build as native executables through mrbbc -> Path B -> tools/pathb-cg
# (scripts/setup-mrbbc-scripts.rb, into build/mrbbc-scripts; scripts/setup-mrbbc-scripts.sh builds
# them when the prerequisites are there). The driver runs such an executable in place of its in-process Ruby when it is built
# and fresh; otherwise it keeps the Ruby, so a checkout that never built them behaves as before. The launchers
# scripts/nfcxx-sanitize, scripts/nfcxx-emit-hip and scripts/nfcxx-state-records make the same choice for a command-line
# caller through scripts/nfcxx-mrbbc-fresh.sh, the same rule in bash (tests/driver-mrbbc/run.sh checks they agree).
#
# Fresh means: the executable has a stamp, NAME.stamp next to it, that the build wrote, and no file the stamp lists is newer
# than the executable or gone. The stamp lists every input of the build: the helper's sources, the compiler's Ruby files that
# the build actually loaded (bc2cpp, mrbc_rb, script_world, pathb-qbe-emit.rb, this file and the setup script), the runtime's
# C files, the code generator (scripts/mrbbc-codegen, tools/pathb-cg) and the mrbbc_lower executable it ran, the mrbbc_lower sources, the Onigmo archive and Gemfile.lock. So an edit
# to the compiler, a rebuilt QBE or a new registry entry makes the helpers stale, and the check stats only the 50-odd files a
# build reads (not the whole bc2cpp tree), which keeps it cheap on the driver's hot path. The stamp also carries a digest of
# those files' contents and of the build's settings: the setup script compares it to skip a rebuild whose inputs are the same
# bytes (a fresh checkout, a restored cache, a rebuilt but identical QBE) and only refreshes the executable's time.
#
# Each helper's NFCXX_<NAME>_BACKEND picks: auto (the default; the executable when fresh, else Ruby), ruby (always Ruby) or
# mrbbc (the executable, and a refusal when it is missing or stale).

require "open3"

module NfcxxMrbbc
  module_function

  ROOT = File.expand_path("..", __dir__)

  # the first line of a stamp; the second is "digest HEX root=DIR" (the tree it
  # was built in, whose paths it holds: no other tree may run it, such as an installed copy), every further line one input (repository-relative, or absolute)
  STAMP_HEADER = "nfcxx-mrbbc-stamp 1"

  # inputs of every build that the build does not report itself (setup-mrbbc-scripts.rb adds them to the stamp): the gem
  # versions bc2cpp runs with
  TOOLCHAIN_EXTRA = %w[Gemfile.lock].freeze

  # One entry per compiled helper. name: the executable in build/mrbbc-scripts. var: NFCXX_<NAME>_BACKEND. build: the sources
  # mrbbc compiles, in load order (scripts/setup-mrbbc-scripts.rb). stale: the further sources the executable goes stale against
  # (its Ruby loader). status: true when the entry's last expression is the process status (MRBBC_RETURN_STATUS). script: the
  # Ruby script the driver would otherwise run as a subprocess (NfcxxBody#script_cmd), or nil for a helper the driver calls
  # in-process. For a helper with a large heap (NfcxxMrbbcBuild.runtime): gc_growth: N, a collection once N percent of the live
  # bytes were allocated instead of 300; gc_first: N, none before N MiB were allocated instead of 16 (for a helper that mostly
  # ends before it would need one: the memory goes with the process); gc_max: N, one after N MiB at the latest; small_values: true, values of 4 bytes where the runtime has them;
  # map_reads: true, a large file read whole is mapped into memory (for a helper whose inputs do not change while it runs).
  # threads: true, a runtime with worker threads (ThreadRactor, docs/notes/mrbbc-thread-ractor.md), which has 8-byte values on x86-64 Linux
  # (small_values then says nothing there); elsewhere the helper is built without them and its ThreadRactor.new raises.
  # natives: NAME, the module functions that C does: NAME.c, linked in, and NAME.natives, its --module-natives table.
  # float_inline: false, no Float fast paths and no Floats held unboxed (--no-flt-inline): for a helper that computes with
  # Integers, whose code then tests for no Float; a Float it does meet goes the runtime's way.
  # type_flow: SCOPE, mrbbc's whole-program type flow for the classes under SCOPE (--type-flow-in). With natives, their C
  # functions must only read their arguments and write their result: they call no method and touch no instance variable.
  # threads: true, the runtime with worker threads and the lowering's --thread-state (docs/notes/mrbbc-thread-ractor.md), where
  # the build allows it (NfcxxMrbbcBuild.threads?): the helper has ThreadRactor.
  # (a class, not a keyword_init Struct: the compiled helpers that choose another helper load this file, and mrbbc lowers the
  # class)
  class Helper
    attr_reader :name, :var, :build, :stale, :status, :script, :gc_growth, :gc_first, :gc_max, :small_values, :map_reads, :natives, :type_flow, :float_inline, :threads

    def initialize(name:, var:, build:, stale:, status:, script: nil, gc_growth: nil, gc_first: nil, gc_max: nil, small_values: false,
                   map_reads: false, natives: nil, type_flow: nil, float_inline: true, threads: false)
      @name = name
      @var = var
      @build = build
      @stale = stale
      @status = status
      @script = script
      @gc_growth = gc_growth
      @gc_first = gc_first
      @gc_max = gc_max
      @small_values = small_values
      @map_reads = map_reads
      @natives = natives
      @type_flow = type_flow
      @float_inline = float_inline
      @threads = threads
    end
  end

  HELPER_LIST = [
    Helper.new(name: "nfcxx-sanitize", var: "NFCXX_SANITIZE_BACKEND",
               build: %w[scripts/nfcxx-sanitize-core.rb scripts/nfcxx-sanitize-main.rb], stale: %w[scripts/nfcxx-sanitize.rb],
               status: true),
    Helper.new(name: "nfcxx-emit-hip", var: "NFCXX_EMIT_HIP_BACKEND",
               build: %w[scripts/nfcxx-emit-hip-core.rb scripts/nfcxx-emit-hip-main.rb], stale: %w[scripts/nfcxx-emit-hip.rb],
               status: true),
    Helper.new(name: "nfcxx-state-records", var: "NFCXX_STATE_RECORDS_BACKEND",
               build: %w[scripts/nfcxx-state.rb scripts/nfcxx-state-records-main.rb], stale: %w[scripts/nfcxx-state-records.rb],
               status: false),
    Helper.new(name: "host-sys", var: "NFCXX_HOST_SYS_BACKEND",
               build: %w[scripts/host-sys.rb scripts/host-sys-main.rb], stale: [], status: true, script: "host-sys.rb"),
    Helper.new(name: "nfcxx-depmode", var: "NFCXX_DEPMODE_BACKEND",
               build: %w[scripts/nfcxx-depmode.rb scripts/nfcxx-depmode-main.rb], stale: [], status: true,
               script: "nfcxx-depmode.rb"),
    Helper.new(name: "nfcxx-ensure-tool", var: "NFCXX_ENSURE_TOOL_BACKEND",
               build: %w[scripts/nfcxx-ensure-tool.rb scripts/nfcxx-ensure-tool-main.rb], stale: [], status: true,
               script: "nfcxx-ensure-tool.rb"),
    Helper.new(name: "ecp-arg", var: "NFCXX_ECP_ARG_BACKEND",
               build: %w[scripts/host-sys.rb scripts/driver-state.rb scripts/ecp-arg.rb scripts/ecp-arg-main.rb], stale: [],
               status: true, script: "ecp-arg.rb"),
    Helper.new(name: "nfcxx-preprocess", var: "NFCXX_PREPROCESS_BACKEND",
               build: %w[scripts/nfcxx-preprocess.rb scripts/nfcxx-preprocess-main.rb], stale: [], status: true,
               script: "nfcxx-preprocess.rb"),
    Helper.new(name: "nfcxx-early-exit", var: "NFCXX_EARLY_EXIT_BACKEND",
               build: %w[scripts/nfcxx-early-exit.rb], stale: [], status: true, script: "nfcxx-early-exit.rb"),
    Helper.new(name: "nfcxx-link", var: "NFCXX_LINK_BACKEND",
               build: %w[scripts/nfcxx-link-core.rb scripts/nfcxx-link-main.rb], stale: %w[scripts/nfcxx-link.rb],
               status: true, script: "nfcxx-link.rb"),
    Helper.new(name: "nfcxx-eccp-plan", var: "NFCXX_ECCP_PLAN_BACKEND",
               build: %w[scripts/driver-state.rb scripts/host-sys.rb scripts/ecp-arg.rb scripts/nfcxx-linkargs.rb
                         scripts/nfcxx-eccp-plan.rb scripts/nfcxx-eccp-plan-main.rb], stale: [],
               status: true, script: "nfcxx-eccp-plan.rb"),
    Helper.new(name: "nfcxx-eccp-run", var: "NFCXX_ECCP_RUN_BACKEND",
               build: %w[scripts/nfcxx-eccp-run.rb scripts/nfcxx-eccp-run-main.rb], stale: [],
               status: true, script: "nfcxx-eccp-run.rb"),
    Helper.new(name: "nfcxx-modules-plan", var: "NFCXX_MODULES_PLAN_BACKEND",
               build: %w[scripts/driver-state.rb scripts/nfcxx-modscan-core.rb scripts/nfcxx-modules-plan.rb
                         scripts/nfcxx-modules-plan-main.rb], stale: [],
               status: true, script: "nfcxx-modules-plan.rb"),
    Helper.new(name: "nfcxx-second-pass", var: "NFCXX_SECOND_PASS_BACKEND",
               build: %w[scripts/host-sys.rb scripts/trace.rb scripts/nfcxx-second-pass.rb scripts/nfcxx-second-pass-main.rb],
               stale: [], status: true, script: "nfcxx-second-pass.rb"),
    # scripts/pathb-ir-flat.rb, the IR passes scripts/pathb-cc.rb runs on every Path B unit, whatever its size
    # (docs/notes/pathb-ir-flat.md); what it does not take (status 3) goes to pathb-ir-opt
    Helper.new(name: "pathb-ir-flat", var: "NFCXX_PATHB_IR_FLAT_BACKEND", build: %w[scripts/pathb-ir-flat.rb], stale: [],
               status: false, script: "pathb-ir-flat.rb", gc_growth: 50, small_values: true, threads: true),
    # scripts/pathb-ir-opt.rb, the same passes and more on nested Arrays: pathb-cc.rb runs the executable for an IR of up to NFCXX_IR_OPT_MRBBC_MAX bytes (default 2.5 MiB; docs/notes/mrbbc-pathb-speed.md: faster than CRuby there,
    # startup included, and slower, with a much larger heap, on a real library's units)
    Helper.new(name: "pathb-ir-opt", var: "NFCXX_PATHB_IR_OPT_BACKEND", build: %w[scripts/pathb-ir-opt.rb], stale: [],
               status: false, script: "pathb-ir-opt.rb"),
    # scripts/pathb-qbe-emit.rb, the Ruby emitter of scripts/pathb-cc.rb (--emitter=mruby), which otherwise runs it under CRuby
    # (scripts/mrb.rb): the executable is faster at every size (docs/notes/mrbbc-pathb-speed.md)
    Helper.new(name: "pathb-qbe-emit", var: "NFCXX_PATHB_QBE_EMIT_BACKEND", build: %w[scripts/pathb-qbe-emit.rb], stale: [],
               status: false, script: "pathb-qbe-emit.rb"),
    # The pieces of every compile that ran as their own Ruby processes (docs/notes/mrbbc-driver-helpers.md): the driver's two
    # planners (scripts/nfcxx.rb runs them on each command line) and the runner of a Path B plan, the Path B compile of each
    # unit and its front-end stage, the gcc backend's C compiler (eccp's, through NFCXX_CC), and the link's two runtime
    # archives (pathb-ldrt, ehshim).
    Helper.new(name: "nfcxx-gcc-plan", var: "NFCXX_GCC_PLAN_BACKEND",
               build: %w[scripts/host-sys.rb scripts/driver-state.rb scripts/ecp-arg.rb scripts/nfcxx-linkargs.rb
                         scripts/nfcxx-depmode.rb scripts/nfcxx-mrbbc.rb scripts/pathb-options.rb scripts/nfcxx-gcc-plan.rb scripts/nfcxx-gcc-plan-main.rb],
               stale: [], status: true, script: "nfcxx-gcc-plan.rb"),
    Helper.new(name: "nfcxx-pathb", var: "NFCXX_PATHB_PLAN_BACKEND",
               build: %w[scripts/driver-state.rb scripts/host-sys.rb scripts/nfcxx-objname.rb scripts/nfcxx-isa-macros.rb scripts/nfcxx-mrbbc.rb
                         scripts/pathb-static.rb scripts/pathb-options.rb scripts/nfcxx-pathb.rb scripts/nfcxx-pathb-main.rb], stale: [], status: true, script: "nfcxx-pathb.rb"),
    Helper.new(name: "nfcxx-run", var: "NFCXX_RUN_BACKEND", build: %w[scripts/host-sys.rb scripts/trace.rb scripts/nfcxx-run.rb],
               stale: [], status: false, script: "nfcxx-run.rb"),
    Helper.new(name: "pathb-cc", var: "NFCXX_PATHB_CC_BACKEND",
               build: %w[scripts/host-sys.rb scripts/nfcxx-mrbbc.rb scripts/pathb-vec-helpers.rb scripts/pathb-rv32.rb scripts/pathb-cc.rb], stale: [],
               status: false, script: "pathb-cc.rb"),
    Helper.new(name: "pathb-dump", var: "NFCXX_PATHB_DUMP_BACKEND", build: %w[scripts/host-sys.rb scripts/pathb-rv32.rb scripts/pathb-dump.rb],
               stale: [], status: false, script: "pathb-dump.rb"),
    Helper.new(name: "gcc-cc", var: "NFCXX_GCC_CC_BACKEND", build: %w[scripts/gcc-cc.rb], stale: [], status: false,
               script: "gcc-cc.rb"),
    Helper.new(name: "pathb-ldrt", var: "NFCXX_PATHB_LDRT_BACKEND", build: %w[scripts/state-dir.rb scripts/pathb-ldrt.rb], stale: [], status: false,
               script: "pathb-ldrt.rb"),
    Helper.new(name: "ehshim", var: "NFCXX_EHSHIM_BACKEND", build: %w[scripts/state-dir.rb scripts/ehshim.rb], stale: [], status: false,
               script: "ehshim.rb"),
    # scripts/pathb-ssa-build, the SSA route of scripts/pathb-cc.rb (the default emitter): the IR through pathb-ssa.rb's
    # converter, the e-graph pass and the QBE emitter, then QBE. Built from its libraries in load order and the script itself.
    # pathb-cc.rb runs the executable for an IR of up to NFCXX_SSA_BUILD_MRBBC_MAX bytes (default 16 MiB; the same note).
    # More frequent collections cost it too much: its live data is the whole module.
    Helper.new(name: "pathb-ssa-build", var: "NFCXX_PATHB_SSA_BUILD_BACKEND", gc_growth: 150, gc_first: 64,
               build: %w[scripts/pathb-ssa.rb scripts/pathb-nothrow.rb scripts/pathb-egraph.rb scripts/pathb-ssa-qbe.rb
                         scripts/pathb-a64-thunks.rb scripts/pathb-x87-thunks.rb scripts/pathb-ssa-split.rb
                         scripts/pathb-ssa-build],
               stale: [], status: false, script: "pathb-ssa-build"),
    # the Ruby parts of "nfcxx nix" (docs/notes/nix.md), which build/nfcnix starts through scripts/nfcxx-nix-helper
    Helper.new(name: "nfcxx-nix-helper", var: "NFCXX_NIX_BACKEND",
               build: %w[scripts/nfcxx-nix-host.rb scripts/nfcxx-nix-profile.rb scripts/nfcxx-nix-develop.rb
                         scripts/nfcxx-nix-ref.rb scripts/nfcxx-nix-git.rb scripts/nfcxx-nix-hg.rb scripts/nfcxx-nix-registry.rb
                         scripts/nfcxx-nix-fetch.rb scripts/nfcxx-nix-lock.rb scripts/nfcxx-nix-helper.rb],
               stale: [], status: false, script: "nfcxx-nix-helper.rb"),
    # (add further helpers here, one entry each)
  ].freeze

  # Further scripts with a native build that are not helpers of the driver (but see DRIVER_SCRIPTS): scripts/mrb.rb runs one in place of CRuby
  # when the script it is given is this checkout's own file and the build is fresh (NFCXX_MRB_BACKEND, below). Built on
  # request (scripts/setup-mrbbc-scripts.rb --script=NAME or --mrb-scripts), not by --all but for DRIVER_SCRIPTS; each is on
  # tests/bc2cpp/worlds-mrbbc.list (its build matches CRuby) and tests/mrb-mrbbc checks it through mrb.rb. pathb-qbe-emit.rb
  # and pathb-ir-opt.rb are HELPER_LIST's. pathb-ssa.rb is a library as well (other scripts require it), and its
  # `if $0 == __FILE__` main does not run in a native build: it is built with an entry of its own, scripts/pathb-ssa-main.rb.
  MRB_SCRIPT_LIST = (%w[pathb-cil-emit pathb-borrowck pathb-wasm-emit pathb-wgsl-emit pathb-spirv-emit pathb-spirv-kernel-emit
                        pathb-ssa-structurize llvm-to-pathb sycl-rewrite cpp-feature-checklist cpp-feature-report
                        driver-options response-file pathb-c-emit].map do |name|
    Helper.new(name: name, var: "NFCXX_#{name.upcase.tr('-', '_')}_BACKEND", build: ["scripts/#{name}.rb"], stale: [],
               status: false, script: "#{name}.rb", gc_max: name == "pathb-borrowck" ? 384 : nil,
               # a kernel of a few MB of IR is emitted before a collection would be needed
               gc_first: name == "pathb-spirv-emit" ? 384 : nil)
  end + [
    Helper.new(name: "pathb-ssa", var: "NFCXX_PATHB_SSA_BACKEND", build: %w[scripts/pathb-ssa.rb scripts/pathb-ssa-main.rb],
               stale: [], status: true, script: "pathb-ssa.rb"),
  ]).freeze

  # Those of them that the driver runs through scripts/mrb.rb, which --all builds with its helpers: -fborrowck's checker.
  DRIVER_SCRIPTS = %w[pathb-borrowck].freeze

  # The linker of a link that names none (scripts/nfcxx-default-ld.rb), which --all builds too: it is one of
  # OPT_IN_SCRIPT_LIST, and without its native build such a link is the system linker's.
  DEFAULT_LINKER = "nfld"

  # Multi-file opt-in native builds (setup-mrbbc-scripts.rb --script=NAME) that are not part of --all (but DEFAULT_LINKER) or MRB_SCRIPT_LIST
  # (which tests/mrb-mrbbc checks for single-file scripts listed on worlds-mrbbc.list).
  OPT_IN_SCRIPT_LIST = [
    Helper.new(name: "monomir-to-pathb", var: "NFCXX_MONOMIR_TO_PATHB_BACKEND",
               build: %w[scripts/monomir-no-cache.rb scripts/pathb-asm-entry.rb scripts/monomir-function-cache.rb scripts/monomir-parallel.rb scripts/monomir-recursive.rb scripts/monomir-std.rb scripts/monomir-iter.rb scripts/monomir-scalarize.rb
                         scripts/monomir-loops.rb scripts/monomir-inline.rb scripts/monomir-drops.rb
                         scripts/monomir-alloc.rb scripts/monomir-offset.rb scripts/monomir-vector.rb
                         scripts/monomir-copies.rb scripts/monomir-loads.rb scripts/monomir-bytes.rb scripts/monomir-asm.rb
                         scripts/monomir-to-pathb.rb],
               stale: [], status: false, script: "monomir-to-pathb.rb", gc_first: 128),
    # the linker (docs/notes/nfld.md), which scripts/nfld-launch.sh runs when the build is fresh (--all builds it: DEFAULT_LINKER)
    Helper.new(name: "nfld", var: "NFCXX_NFLD_BACKEND", build: %w[scripts/parallel_map.rb scripts/nfld.rb scripts/nfld-lto.rb scripts/nfld-aarch64.rb scripts/nfld-macho.rb scripts/nfld-macho-link.rb scripts/nfld-macho-partial.rb scripts/nfld-script.rb scripts/nfld-zstd.rb scripts/nfld-riscv.rb scripts/nfld-deflate.rb scripts/nfld-zstd-out.rb scripts/nfld-emit.rb scripts/nfld-debugfile.rb scripts/nfld-gdb-index.rb scripts/nfld-elf32.rb scripts/nfld-main.rb], stale: [], status: true,
               script: "nfld.rb", gc_first: 256, map_reads: true,
               natives: "scripts/nfld-codec", type_flow: "Nfld", float_inline: false, threads: true),
  ].freeze

  HELPERS = HELPER_LIST.to_h { |h| [h.name, h] }.freeze

  # every native build: the driver's helpers, mrb.rb's scripts and opt-in builds (what setup-mrbbc-scripts.rb --script=NAME accepts)
  BUILDS = (HELPER_LIST + MRB_SCRIPT_LIST + OPT_IN_SCRIPT_LIST).to_h { |h| [h.name, h] }.freeze

  # the helper that replaces the Ruby subprocess SCRIPT (a file name under scripts/), or nil
  def for_script(script) = HELPER_LIST.find { |h| h.script == script }

  # the command that runs the planner script SCRIPT outside the body (NfcxxBody#script_cmd is the body's): its helper when one
  # is registered and fresh for ENV, else RUBY and the script. A forced mrbbc mode that cannot be met keeps the Ruby here: the
  # body's own calls are where the refusal is made. A ROOT other than this checkout (a test's stub tree) is always its Ruby.
  def script_command(script, ruby, env = ENV, root: ROOT)
    path = File.join(root, "scripts", script)
    return [ruby, path] unless File.expand_path(root) == ROOT

    helper = for_script(script)
    exe = helper && begin
      exe(helper.name, env)
    rescue Unavailable
      nil
    end
    exe ? [exe] : [ruby, path]
  end

  class Unavailable < StandardError; end

  def exe_path(name) = File.join(ROOT, "build", "mrbbc-scripts", name)

  # the sources of NAME (repository-relative): what it is compiled from and its Ruby loader
  def sources(name)
    h = BUILDS.fetch(name)
    h.stale + h.build
  end

  def stamp_path(exe) = "#{exe}.stamp"

  def fresh?(name) = stamp_fresh?(exe_path(name))

  # EXE is built, has a stamp, and no input the stamp lists is gone or newer than EXE (the rule of nfcxx-mrbbc-fresh.sh)
  def stamp_fresh?(exe, root = ROOT)
    return false unless File.executable?(exe)
    built = File.mtime(exe)
    lines = File.read(stamp_path(exe)).split("\n")
    return false unless lines[0] == STAMP_HEADER && lines[1].to_s.start_with?("digest ") && built_in?(lines[1], root)
    lines.drop(2).all? do |path|
      full = path.start_with?("/") ? path : File.join(root, path)
      File.mtime(full) <= built
    end
  rescue SystemCallError
    false
  end

  # the stamp's second LINE names ROOT (a line without a tree is taken for any)
  def built_in?(line, root)
    at = line.index(" root=")
    return true if at.nil?

    dir = line[(at + 6)..]
    dir == root || File.realpath(dir) == File.realpath(root)
  rescue SystemCallError
    false
  end

  # the inputs a stamp lists, or nil when there is no valid stamp
  def stamp_inputs(exe)
    lines = File.read(stamp_path(exe)).split("\n")
    lines[0] == STAMP_HEADER && lines[1].to_s.start_with?("digest ") ? lines.drop(2) : nil
  rescue SystemCallError
    nil
  end

  # PATH as a stamp lists it: repository-relative when it is in the repository, else absolute
  def stamp_name(path, root = ROOT)
    path = File.expand_path(path, root)
    [root, (File.realpath(root) rescue root)].uniq.each do |r|
      return path.delete_prefix("#{r}/") if path.start_with?("#{r}/")
    end
    path
  end

  # the digest of a build: its SETTINGS (strings) and the contents of INPUTS (stamp names)
  def inputs_digest(settings, inputs, root = ROOT)
    require "digest"
    d = Digest::SHA256.new
    settings.each { |s| d << "s #{s}\n" }
    inputs.each do |path|
      full = path.start_with?("/") ? path : File.join(root, path)
      d << "f #{path}\n" << (File.file?(full) ? Digest::SHA256.file(full).hexdigest : "missing") << "\n"
    end
    d.hexdigest
  end

  # write EXE's stamp (atomically): the digest of SETTINGS and INPUTS, then INPUTS
  def write_stamp(exe, settings, inputs, root = ROOT)
    stamp = stamp_path(exe)
    File.write("#{stamp}.tmp", [STAMP_HEADER, "digest #{inputs_digest(settings, inputs, root)} root=#{root}", *inputs].join("\n") + "\n")
    File.rename("#{stamp}.tmp", stamp)
  end

  # EXE has a stamp whose digest is that of SETTINGS and of the current contents of the inputs it lists: the build would give
  # the same executable. Its time is then made current, so it is fresh again (a checkout or a cache restore leaves the
  # inputs newer than the executable without changing them).
  def up_to_date!(exe, settings, root = ROOT)
    inputs = stamp_inputs(exe)
    return false unless inputs && File.executable?(exe)
    line = File.foreach(stamp_path(exe)).first(2)[1].to_s.chomp
    return false unless built_in?(line, root) && line.split(" ")[1] == inputs_digest(settings, inputs, root)
    now = Time.now
    File.utime(now, now, exe) unless stamp_fresh?(exe, root)
    true
  rescue SystemCallError
    false
  end

  # the executable to run for NAME, or nil for the in-process Ruby; Unavailable when NFCXX_<NAME>_BACKEND=mrbbc and it is not fresh
  def exe(name, env = ENV)
    var = BUILDS.fetch(name).var
    mode = env[var].to_s
    mode = "auto" if mode.empty?
    case mode
    when "ruby" then nil
    when "auto" then fresh?(name) ? exe_path(name) : nil
    when "mrbbc"
      return exe_path(name) if fresh?(name)
      raise Unavailable, "nfcxx: #{name}: compiled executable missing or stale; run scripts/setup-mrbbc-scripts.sh"
    else
      raise Unavailable, "#{var} must be auto, ruby or mrbbc"
    end
  end

  # scripts/mrb.rb's choice for SCRIPT (the path it was given): the native build to run in place of CRuby, or nil to run it
  # under CRuby. NFCXX_MRB_BACKEND: auto (the default; the build when SCRIPT is this checkout's own copy of a script that has
  # one, and that build is fresh for the script's own NFCXX_<NAME>_BACKEND, where ruby means CRuby here too), ruby (always
  # CRuby) or mrbbc (the build, and Unavailable when there is none or it is not fresh).
  def mrb_exe(script, env = ENV)
    mode = env["NFCXX_MRB_BACKEND"].to_s
    mode = "auto" if mode.empty?
    raise Unavailable, "mrb: NFCXX_MRB_BACKEND must be auto, ruby or mrbbc" unless %w[auto ruby mrbbc].include?(mode)
    return nil if mode == "ruby"

    base = File.basename(script.to_s)
    helper = BUILDS.values.find { |h| h.script == base }
    own = File.join(ROOT, "scripts", base)
    listed = helper && File.file?(script.to_s) && File.identical?(script.to_s, own)
    if mode == "mrbbc"
      raise Unavailable, "mrb: #{script} has no native build (scripts/nfcxx-mrbbc.rb)" unless listed
      return exe_path(helper.name) if fresh?(helper.name)
      raise Unavailable, "mrb: #{helper.name}: native build missing or stale; run scripts/setup-mrbbc-scripts.rb --script=#{helper.name}"
    end
    listed ? exe(helper.name, env) : nil
  end

  # run the executable: [stdout, stderr, status] (binary strings); nil when it could not be started, so the caller falls back
  def run(exe, args)
    out, err, st = Open3.capture3(exe, *args, binmode: true)
    [out, err, st.exitstatus || 128 + st.termsig.to_i]
  rescue SystemCallError
    nil
  end
end
