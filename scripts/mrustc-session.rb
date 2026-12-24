#!/usr/bin/env ruby
# One build per line. The server reads requests only on object cache misses.
require "tmpdir"
require "fileutils"
require "io/nonblock"
require "socket"
require_relative "pathb-cg"

abort "usage: #{$0} main.rs -o program [crate flags]" unless ARGV.size >= 3 && ARGV[1] == "-o"
root = File.expand_path("..", __dir__)
src, out = ARGV.values_at(0, 2).map { |arg| File.absolute_path(arg) }
# The parent and every driver invocation must agree on the arguments.
# Keep library lookup inside the directory watched by snapshot below.
flags = ARGV.drop(3)
PathbCg.path if ENV["NFCXX_QBE"].to_s.empty?   # (built before the workers ask it what it has)
compiler = File.absolute_path(ENV.fetch("MRUSTC", "#{root}/build/mrustc/src/bin/mrustc"))
server = File.join(File.dirname(compiler), "mrustc-session")
std = File.absolute_path(ENV.fetch("MRUSTC_STD", "#{root}/build/mrustc/src/output-1.90.0"))
i = 0
while i < flags.size
  flag = flags[i]
  i += 1
  next if flag == "-O"

  value = flags[i]
  abort "Missing value for #{flag}" unless value && !value.start_with?("-")
  case flag
  when "--crate-name", "--crate-tag", "--cfg"
    # The shell driver treats any argument ending in .rs as its input.
    abort "Ambiguous value for #{flag}" if value.end_with?(".rs")
  when "--crate-type"
    abort "Only binary crates are supported" unless value == "bin"
  when "--extern"
    name, path = value.split("=", 2)
    abort "Expected --extern name=path.rlib" unless path && !name.empty?
    path = File.absolute_path(path)
    unless File.dirname(path) == std && path.end_with?(".rlib") && File.file?(path)
      abort "Session dependencies must be .rlib files in MRUSTC_STD"
    end
    flags[i] = "#{name}=#{path}"
  else
    abort "Unsupported session flag #{flag}"
  end
  i += 1
end

# The snapshot compiler starts each build from a saved image of the bound libraries, which
# is the state a fork server's child inherits. With it no compiler parent is needed, and
# the first build does not wait for one to load the libraries.
snapshot_compiler = "#{compiler}-snapshot"
unless ENV["NFCXX_MRUSTC_SNAPSHOT"] != "0" && ENV["MRUSTC"].to_s.empty? && File.executable?(snapshot_compiler) &&
       File.mtime(snapshot_compiler) >= File.mtime(compiler)
  snapshot_compiler = nil
end
unless snapshot_compiler || (File.executable?(server) && File.mtime(server) >= File.mtime(compiler))
  abort "Run scripts/setup-mrustc-session.sh after building mrustc"
end

def stamp(path)
  stat = File.stat(path)
  [path, stat.dev, stat.ino, stat.size, stat.ctime]
end

def snapshot(std)
  Dir.glob("*.rlib{,.hir,.mir,.o}", base: std).map { |name| stamp(File.join(std, name)) }
end

def with_server(root, server, src, std, flags, dir)
  env = { "MRUSTC" => server, "MRUSTC_STD" => std,
          "MRUSTC_TARGET_VER" => ENV.fetch("MRUSTC_TARGET_VER", "1.90") }
  pipes = {}
  unless server.end_with?("-snapshot")
    env["NFCXX_MRUSTC_SESSION_DIR"] = dir
    requests, send_request = IO.pipe
    results, send_result = IO.pipe
    [requests, send_request, results, send_result].each { |io| io.nonblock = false }
    parent_env = env.merge("NFCXX_SESSION_PREBIND" => flags.include?("--extern") ? nil : "1")
    pid = spawn(parent_env, server, src, "-o", "#{dir}/prog", "-L", std, "--edition", "2021",
                "-C", "codegen-type=monomir", *flags, chdir: root, in: requests, 3 => send_result,
                [:out, :err] => ["#{dir}/log", "a"])
    requests.close
    send_result.close
    pipes = { 8 => send_request, 9 => results }
  end
  begin
    backend_client, backend_worker = UNIXSocket.pair
    backend_client.nonblock = backend_worker.nonblock = false
    backend_pid = spawn(env, "ruby", "--disable-gems", "scripts/mrustc-backend-session.rb",
                        chdir: root, in: backend_worker, out: backend_worker)
    backend_worker.close
    pipes[7] = backend_client
    env["NFCXX_MRUSTC_BACKEND_SESSION"] = "1"
    unless ENV["NFCXX_CACHE"].to_s.empty?
      client, worker = UNIXSocket.pair
      client.nonblock = worker.nonblock = false
      cache_pid = spawn(env, "ruby", "--disable-gems", "scripts/mrustc-cache.rb", "--session",
                        chdir: root, in: worker, out: worker)
      worker.close
      pipes[6] = client
      env["NFCXX_MRUSTC_CACHE_SESSION"] = "1"
    end
    yield env, pipes
  ensure
    client&.close
    Process.wait(cache_pid) if cache_pid
    backend_client&.close
    Process.wait(backend_pid) if backend_pid
    if pid
      send_request.close
      results.close
      _, status = Process.wait2(pid)
      abort "mrustc session exited unexpectedly" unless status.success?
    end
  end
end

$stdout.sync = true
server = snapshot_compiler if snapshot_compiler
tools = [compiler, server, "#{root}/scripts/mrustc-cache.rb", "#{root}/scripts/mrustc-backend-session.rb"]
toolchain = tools.map { |path| stamp(path) }
inputs = snapshot(std)
Dir.mktmpdir do |dir|
  # Keep the pending request when a dependency changes. The old parent
  # must exit before the replacement can use the same output directory.
  pending = false
  loop do
    with_server(root, server, src, std, flags, dir) do |env, pipes|
      loop do
        exit unless pending || STDIN.gets
        abort "Toolchain changed, restart the session" unless tools.map { |path| stamp(path) } == toolchain
        current = snapshot(std)
        if current != inputs
          pending = true
          inputs = current
          break
        end
        pending = false
        File.delete("#{dir}/prog.mir") if File.exist?("#{dir}/prog.mir")
        File.write("#{dir}/log", "")
        # The build's own directory, emptied here: the driver then runs neither mktemp nor rm.
        build_tmp = "#{dir}/build"
        FileUtils.rm_rf(build_tmp)
        Dir.mkdir(build_tmp, 0o700)
        ok = system(env.merge("NFCXX_BUILD_TMP" => build_tmp), "#{root}/scripts/mrustc-monomir.sh", src, "-o", out, *flags,
                    pipes.merge(in: File::NULL))
        puts(ok ? "ok" : "failed")
      end
    end
  end
end
