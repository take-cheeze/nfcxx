#!/usr/bin/env -S ruby --disable-gems
# One build per line. The server reads requests only on object cache misses.
# (Without RubyGems, which takes 40 ms to start; tmpdir and fileutils are loaded once a build has been answered.)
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
  # (the worker reads what the driver restores: the same shared assembly, whose default is the driver's)
  shared = ENV.fetch("NFCXX_ASM_SHARED") { "#{ENV['NFCXX_MRUSTC_SNAPSHOT_DIR'].to_s.empty? ? "#{std}/nfcxx-snapshot" : ENV['NFCXX_MRUSTC_SNAPSHOT_DIR']}/asm" }
  env = { "MRUSTC" => server, "MRUSTC_STD" => std, "NFCXX_ASM_SHARED" => shared.empty? ? "" : File.absolute_path(shared),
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
    # The backend worker. A build with nothing to restore does without it (session_leave in scripts/mrustc-monomir.sh). With a
    # cache directory it starts beside such a build all the same, while the frontend is one process: an edit that follows at
    # once finds it. Without one it starts when something has been written to it after all.
    backend_client, backend_worker = UNIXSocket.pair
    backend_client.nonblock = backend_worker.nonblock = false
    backend_pid = starter = nil
    lock = Mutex.new
    start_backend = lambda do
      lock.synchronize do
        next if backend_pid

        backend_pid = spawn(env, "ruby", "--disable-gems", "-r#{root}/scripts/nfcxx-iseq-cache.rb", "scripts/mrustc-backend-session.rb",
                            chdir: root, in: backend_worker, out: backend_worker)
        starter.kill.join if starter && starter != Thread.current   # (it waits for the socket closed here)
        backend_worker.close
      end
    end
    if CACHE
      start_backend.call
    else
      starter = Thread.new do
        backend_worker.wait_readable
        start_backend.call
      end
    end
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
    yield env, pipes, backend_client
  ensure
    starter&.kill&.join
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

CACHE = ENV["NFCXX_CACHE"].to_s.empty? ? nil : File.absolute_path(ENV["NFCXX_CACHE"])

# The compiler for the next build, started here before the driver, whose own start and the checks of the toolchain then run
# beside it: where the driver would start it before its lookup (frontend_start in scripts/mrustc-monomir.sh, whose command and
# conditions these are), or has no lookup. Returns its pid, and a pipe that gives the driver its status. A caller that has no
# use for it kills it.
def start_frontend(root, compiler, src, out, std, flags, build)
  return nil unless ENV["MRUSTC_NFCC_KEEP"].to_s.empty?
  return nil if CACHE && File.exist?("#{CACHE}/mrustc") &&
                !(File.file?(out) && File.file?(src) && File.mtime(src) > File.mtime(out))

  Dir.mkdir("#{build}/early")
  status, answer = IO.pipe
  status.nonblock = answer.nonblock = false
  # (the compiler says itself when its files are complete, before the end of its process: its line is the first then)
  pid = spawn({ "MRUSTC_TARGET_VER" => ENV.fetch("MRUSTC_TARGET_VER", "1.90"), "NFCXX_MRUSTC_DONE_FD" => "3" }, compiler, src,
              "-o", "#{build}/early/prog", "-L", std, "--edition", "2021", "-C", "codegen-type=monomir", *flags,
              chdir: root, in: File::NULL, [:out, :err] => "#{build}/mrustc.log", 3 => answer)
  waiter = Thread.new do
    result = Process.wait2(pid)[1]
    answer.puts(result.exitstatus || 1)
    answer.close
  end
  [pid, status, waiter]
end

def stop_frontend(frontend)
  pid, status, waiter = frontend
  Process.kill(:TERM, pid) if waiter.alive?
  waiter.join
  status.close
rescue Errno::ESRCH
  waiter.join
  status.close
end

$stdout.sync = true
server = snapshot_compiler if snapshot_compiler
tools = [compiler, server, "#{root}/scripts/mrustc-cache.rb", "#{root}/scripts/mrustc-backend-session.rb"]
toolchain = tools.map { |path| stamp(path) }
inputs = nil   # (read with the first build's frontend running)

# A directory of the session, or of one build. (Dir.mktmpdir without its library: the name is new or the mkdir fails.)
def new_dir
  base = ENV["TMPDIR"].to_s.empty? ? "/tmp" : File.absolute_path(ENV["TMPDIR"])
  dir = "#{base}/nfcxx-session-#{Process.pid}-#{Random.urandom(8).unpack1("H*")}"
  Dir.mkdir(dir, 0o700)
  dir
end

def remove(dir)
  require "fileutils"
  FileUtils.rm_rf(dir)
end

dir = new_dir
# The build's own directory, made before its request: the driver then runs neither mktemp nor rm.
build = new_dir
begin
  # Keep the pending request when a dependency changes. The old parent
  # must exit before the replacement can use the same output directory.
  pending = false
  first = nil
  if snapshot_compiler
    # (the first build's compiler does not wait for the workers either)
    exit unless STDIN.gets
    pending = true
    first = start_frontend(root, server, src, out, std, flags, build)
  end
  inputs = snapshot(std)
  loop do
    with_server(root, server, src, std, flags, dir) do |env, pipes, backend|
      loop do
        exit unless pending || STDIN.gets
        frontend = first || (start_frontend(root, server, src, out, std, flags, build) if snapshot_compiler)
        first = nil
        begin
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
          build_env = env.merge("NFCXX_BUILD_TMP" => build)
          build_env["NFCXX_EARLY_FRONTEND"] = "14" if frontend
          fds = frontend ? pipes.merge(14 => frontend[1]) : pipes
          ok = system(build_env, "#{root}/scripts/mrustc-monomir.sh", src, "-o", out, *flags, fds.merge(in: File::NULL))
          puts(ok ? "ok" : "failed")
        ensure
          if frontend
            stop_frontend(frontend)
            frontend = nil
          end
          # (a directory that the driver's work after the build has taken over is removed by that)
          ended = build
          build = new_dir
          if File.exist?("#{ended}/learn") && File.exist?("#{ended}/prog.mir")
            # A build that the worker did not do: it learns its dump (session_learn in the driver).
            File.rename("#{ended}/prog.mir", "#{dir}/learn.mir")
            learn = File.read("#{ended}/learn").split("\0", -1)[0...-1]
          end
          remove(ended) unless File.exist?("#{ended}/taken")
        end
        next unless learn

        fields = ["learn", "#{dir}/learn.mir", *learn]
        learn = nil
        # (no answer: a build that asks for nothing of the worker need not wait for it to start)
        backend.write([fields.size, *fields].map { |field| "#{field}\0" }.join)
      end
    end
  end
ensure
  stop_frontend(first) if first
  remove(build)
  remove(dir)
end
