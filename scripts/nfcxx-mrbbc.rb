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

  class Unavailable < StandardError; end

  def exe_path(name) = File.join(ROOT, "build", "mrbbc-scripts", name)

  # the sources of NAME (repository-relative), as its launcher lists them
  def sources(name) = HELPERS.fetch(name)[1]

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
