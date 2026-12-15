#!/usr/bin/env ruby
# One build per line. The server reads requests only on object cache misses.
require "tmpdir"
require "io/nonblock"

abort "usage: #{$0} main.rs -o program" unless ARGV.size == 3 && ARGV[1] == "-o"
root = File.expand_path("..", __dir__)
src, out = [ARGV.first, ARGV.last].map { |arg| File.absolute_path(arg) }
compiler = File.absolute_path(ENV.fetch("MRUSTC", "#{root}/build/mrustc/src/bin/mrustc"))
server = File.join(File.dirname(compiler), "mrustc-session")
std = File.absolute_path(ENV.fetch("MRUSTC_STD", "#{root}/build/mrustc/src/output-1.90.0"))
unless File.executable?(server) && File.mtime(server) >= File.mtime(compiler)
  abort "Run scripts/setup-mrustc-session.sh after building mrustc"
end

def snapshot(server, std)
  [server, *Dir.glob("*.rlib{,.hir,.mir}", base: std).map { |name| File.join(std, name) }].map do |path|
    stat = File.stat(path)
    [path, stat.ino, stat.size, stat.ctime]
  end
end

$stdout.sync = true
inputs = snapshot(server, std)
Dir.mktmpdir do |dir|
  env = { "MRUSTC" => server, "MRUSTC_STD" => std, "NFCXX_MRUSTC_SESSION_DIR" => dir,
          "MRUSTC_TARGET_VER" => ENV.fetch("MRUSTC_TARGET_VER", "1.90") }
  requests, send_request = IO.pipe
  results, send_result = IO.pipe
  [requests, send_request, results, send_result].each { |io| io.nonblock = false }
  pid = spawn(env, server, src, "-o", "#{dir}/prog", "-L", std, "--edition", "2021",
              "-C", "codegen-type=monomir", chdir: root, in: requests, 3 => send_result,
              [:out, :err] => ["#{dir}/log", "a"])
  requests.close
  send_result.close
  begin
    STDIN.each_line do
      abort "Toolchain changed, restart the session" unless snapshot(server, std) == inputs
      File.delete("#{dir}/prog.mir") if File.exist?("#{dir}/prog.mir")
      File.write("#{dir}/log", "")
      ok = system(env, "#{root}/scripts/mrustc-monomir.sh", src, "-o", out,
                  in: File::NULL, 8 => send_request, 9 => results)
      puts(ok ? "ok" : "failed")
    end
  ensure
    send_request.close
    results.close
    _, status = Process.wait2(pid)
    abort "mrustc session exited unexpectedly" unless status.success?
  end
end
