#!/usr/bin/env ruby
# One build per line. The server reads requests only on object cache misses.
require "tmpdir"
require "io/nonblock"

abort "usage: #{$0} main.rs -o program [crate flags]" unless ARGV.size >= 3 && ARGV[1] == "-o"
root = File.expand_path("..", __dir__)
src, out = ARGV.values_at(0, 2).map { |arg| File.absolute_path(arg) }
# The parent and every driver invocation must agree on the arguments.
# Keep library lookup inside the directory watched by snapshot below.
flags = ARGV.drop(3)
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

unless File.executable?(server) && File.mtime(server) >= File.mtime(compiler)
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
  env = { "MRUSTC" => server, "MRUSTC_STD" => std, "NFCXX_MRUSTC_SESSION_DIR" => dir,
          "MRUSTC_TARGET_VER" => ENV.fetch("MRUSTC_TARGET_VER", "1.90") }
  requests, send_request = IO.pipe
  results, send_result = IO.pipe
  [requests, send_request, results, send_result].each { |io| io.nonblock = false }
  parent_env = env.merge("NFCXX_SESSION_PREBIND" => flags.include?("--extern") ? nil : "1")
  pid = spawn(parent_env, server, src, "-o", "#{dir}/prog", "-L", std, "--edition", "2021",
              "-C", "codegen-type=monomir", *flags, chdir: root, in: requests, 3 => send_result,
              [:out, :err] => ["#{dir}/log", "a"])
  requests.close
  send_result.close
  begin
    yield env, send_request, results
  ensure
    send_request.close
    results.close
    _, status = Process.wait2(pid)
    abort "mrustc session exited unexpectedly" unless status.success?
  end
end

$stdout.sync = true
toolchain = [stamp(compiler), stamp(server)]
inputs = snapshot(std)
Dir.mktmpdir do |dir|
  # Keep the pending request when a dependency changes. The old parent
  # must exit before the replacement can use the same output directory.
  pending = false
  loop do
    with_server(root, server, src, std, flags, dir) do |env, send_request, results|
      loop do
        exit unless pending || STDIN.gets
        abort "Toolchain changed, restart the session" unless [stamp(compiler), stamp(server)] == toolchain
        current = snapshot(std)
        if current != inputs
          pending = true
          inputs = current
          break
        end
        pending = false
        File.delete("#{dir}/prog.mir") if File.exist?("#{dir}/prog.mir")
        File.write("#{dir}/log", "")
        ok = system(env, "#{root}/scripts/mrustc-monomir.sh", src, "-o", out, *flags,
                    in: File::NULL, 8 => send_request, 9 => results)
        puts(ok ? "ok" : "failed")
      end
    end
  end
end
