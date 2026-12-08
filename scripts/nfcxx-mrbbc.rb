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
               tests/mrbbc/runtime/mrbrt_uv.c tests/mrbbc/runtime/mrbrt_uv.h tests/mrbbc/runtime/uv_driver.c
               build/mrbbc/mrbbc_lower].freeze

  # One entry per compiled helper. name: the executable in build/mrbbc-scripts. var: NFCXX_<NAME>_BACKEND. build: the sources
  # mrbbc compiles, in load order (scripts/setup-mrbbc-scripts.rb). stale: the further sources the executable goes stale against
  # (its Ruby loader). status: true when the entry's last expression is the process status (MRBBC_RETURN_STATUS). script: the
  # Ruby script the driver would otherwise run as a subprocess (NfcxxBody#script_cmd), or nil for a helper the driver calls
  # in-process.
  Helper = Struct.new(:name, :var, :build, :stale, :status, :script, keyword_init: true)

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
    # (add further helpers here, one entry each)
  ].freeze

  HELPERS = HELPER_LIST.to_h { |h| [h.name, h] }.freeze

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

  # the sources of NAME (repository-relative), as its launcher lists them
  def sources(name)
    h = HELPERS.fetch(name)
    h.stale + h.build + RUNTIME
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
    var = HELPERS.fetch(name).var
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
