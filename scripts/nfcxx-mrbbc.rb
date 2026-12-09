# The driver's compiled helpers: three of its Ruby pieces also build as native executables through mrbbc -> Path B -> QBE
# (scripts/setup-mrbbc-scripts.rb, into build/mrbbc-scripts). The driver runs such an executable in place of its in-process
# Ruby when it is built and newer than every source it was built from; otherwise it keeps the Ruby, so a checkout that never
# built them behaves as before. The launchers scripts/nfcxx-sanitize, scripts/nfcxx-emit-hip and scripts/nfcxx-state-records
# make the same choice for a command-line caller, from the same source lists (tests/driver-mrbbc/run.sh checks they agree).
#
# Each helper's NFCXX_<NAME>_BACKEND picks: auto (the default; the executable when fresh, else Ruby), ruby (always Ruby) or
# mrbbc (the executable, and a refusal when it is missing or stale).

require "open3"

module NfcxxMrbbc
  module_function

  ROOT = File.expand_path("..", __dir__)

  RUNTIME = %w[scripts/setup-mrbbc-scripts.rb bc2cpp/tools/script_world/mrbbc_build.rb scripts/pathb-qbe-emit.rb
               tests/mrbbc/runtime/mrbrt.c tests/mrbbc/runtime/mrbrt.h tests/mrbbc/runtime/mrbbc_builtin_names.inc
               tests/mrbbc/runtime/mrbrt_internal.h tests/mrbbc/runtime/mrbrt_crmath.c tests/mrbbc/runtime/mrbrt_gem_complex.c
               tests/mrbbc/runtime/mrbrt_gem_enum_lazy.c tests/mrbbc/runtime/mrbrt_gem_random.c tests/mrbbc/runtime/mrbrt_gem_time.c
               tests/mrbbc/runtime/mrbrt_uv.c tests/mrbbc/runtime/mrbrt_uv.h tests/mrbbc/runtime/uv_driver.c
               build/mrbbc/mrbbc_lower].freeze

  # name => [the backend variable, the sources the executable is stale against]
  HELPERS = {
    "nfcxx-sanitize" => ["NFCXX_SANITIZE_BACKEND",
                         %w[scripts/nfcxx-sanitize.rb scripts/nfcxx-sanitize-core.rb scripts/nfcxx-sanitize-main.rb] + RUNTIME],
    "nfcxx-emit-hip" => ["NFCXX_EMIT_HIP_BACKEND",
                         %w[scripts/nfcxx-emit-hip.rb scripts/nfcxx-emit-hip-core.rb scripts/nfcxx-emit-hip-main.rb] + RUNTIME],
    "nfcxx-state-records" => ["NFCXX_STATE_RECORDS_BACKEND",
                              %w[scripts/nfcxx-state.rb scripts/nfcxx-state-records.rb scripts/nfcxx-state-records-main.rb] + RUNTIME],
  }.freeze

  # Whole scripts with a native build: scripts/mrb.rb runs build/mrbbc-scripts/NAME in place of the mruby interpreter when it is
  # fresh (NFCXX_MRB_BACKEND, below). NAME => the script's closing statements, which the build replaces with `main(ARGV)` (its
  # Integer is the exit status, as `exit(rc) if rc != 0` makes it). Each one passes its world's whole corpus natively against
  # CRuby (tests/bc2cpp/worlds-mrbbc.list); a script is listed here only then. The build is
  # `ruby scripts/setup-mrbbc-scripts.rb --script=NAME` (or --all).
  MAIN_TAIL = "rc = main(ARGV)\nexit(rc) if rc != 0\n"
  SCRIPTS = {
    "pathb-qbe-emit" => MAIN_TAIL, "pathb-cil-emit" => MAIN_TAIL, "pathb-borrowck" => MAIN_TAIL,
    "pathb-wasm-emit" => MAIN_TAIL, "pathb-wgsl-emit" => MAIN_TAIL, "pathb-spirv-emit" => MAIN_TAIL,
    "pathb-spirv-kernel-emit" => MAIN_TAIL, "pathb-ssa-structurize" => MAIN_TAIL, "llvm-to-pathb" => MAIN_TAIL,
    "sycl-rewrite" => MAIN_TAIL, "cpp-feature-checklist" => MAIN_TAIL, "cpp-feature-report" => MAIN_TAIL,
    "driver-options" => MAIN_TAIL, "response-file" => MAIN_TAIL,
    "pathb-ssa" => "if $0 == __FILE__\n  rc = main(ARGV)\n  exit(rc) if rc != 0\nend\n",
    "pathb-ir-opt" => "unless $pathb_ir_opt_lib\n  rc = main(ARGV)\n  exit(rc) if rc != 0\nend\n",
  }.freeze

  class Unavailable < StandardError; end

  def exe_path(name) = File.join(ROOT, "build", "mrbbc-scripts", name)

  # the sources of NAME (repository-relative): a helper's as its launcher lists them; a whole script's file and the runtime
  def sources(name)
    return HELPERS[name][1] if HELPERS.key?(name)
    raise KeyError, "no native build named #{name}" unless SCRIPTS.key?(name)
    ["scripts/#{name}.rb", *RUNTIME]
  end

  # The native build scripts/mrb.rb runs for SCRIPT (a path, its first argument), or nil to interpret SCRIPT with mruby.
  # NFCXX_MRB_BACKEND: auto (the default; the build when SCRIPT is one of SCRIPTS, this checkout's own file, and the build is
  # fresh), mruby (always the interpreter) or mrbbc (the build, and Unavailable when there is none or it is stale).
  def script_exe(script, env = ENV)
    mode = env["NFCXX_MRB_BACKEND"].to_s
    mode = "auto" if mode.empty?
    raise Unavailable, "mrb: NFCXX_MRB_BACKEND must be auto, mruby or mrbbc" unless %w[auto mruby mrbbc].include?(mode)
    return nil if mode == "mruby"
    name = File.basename(script.to_s, ".rb")
    own = File.join(ROOT, "scripts", "#{name}.rb")
    listed = SCRIPTS.key?(name) && File.file?(script.to_s) && File.identical?(script.to_s, own)
    return exe_path(name) if listed && fresh?(name)
    return nil if mode == "auto"
    raise Unavailable, "mrb: #{script} has no native build (NFCXX_MRB_BACKEND=mrbbc runs only #{SCRIPTS.keys.join(", ")})" unless listed
    raise Unavailable, "mrb: #{name}: native build missing or stale; run ruby scripts/setup-mrbbc-scripts.rb --script=#{name}"
  end

  def fresh?(name)
    exe = exe_path(name)
    return false unless File.file?(exe) && File.executable?(exe)
    built = File.mtime(exe)
    sources(name).all? do |src|
      path = File.join(ROOT, src)
      !File.exist?(path) || File.mtime(path) <= built
    end
  end

  # the executable to run for NAME, or nil for the in-process Ruby; Unavailable when NFCXX_<NAME>_BACKEND=mrbbc and it is not fresh
  def exe(name, env = ENV)
    var = HELPERS.fetch(name)[0]
    mode = env[var].to_s
    mode = "auto" if mode.empty?
    case mode
    when "ruby" then nil
    when "auto" then fresh?(name) ? exe_path(name) : nil
    when "mrbbc"
      return exe_path(name) if fresh?(name)
      raise Unavailable, "nfcxx: #{name}: compiled executable missing or stale; run ruby scripts/setup-mrbbc-scripts.rb --script=#{name}"
    else
      raise Unavailable, "#{var} must be auto, ruby or mrbbc"
    end
  end

  # run the executable: [stdout, stderr, status] (binary strings); nil when it could not be started, so the caller falls back
  def run(exe, args)
    out, err, st = Open3.capture3(exe, *args, binmode: true)
    [out, err, st.exitstatus || 128 + st.termsig.to_i]
  rescue SystemCallError
    nil
  end
end
