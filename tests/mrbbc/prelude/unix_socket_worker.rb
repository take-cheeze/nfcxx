# UNIX domain sockets, IO.select, and a spawned worker that gets descriptors (Discourse's libvips worker)
require "socket"
require "tmpdir"
require "rbconfig"
dir = Dir.mktmpdir("mrbbc-unix-")
path = File.join(dir, "socket")
begin; Addrinfo.unix(path).connect(timeout: 1); rescue Errno::ENOENT; p :enoent; end
server = UNIXServer.new(path)
p server.path == path, File.exist?(path), server.fileno > 2
p server.accept_nonblock(exception: false)
begin; server.accept_nonblock; rescue IO::WaitReadable => e; p e.class; end
begin; UNIXServer.new(path); rescue Errno::EADDRINUSE; p :in_use; end
client = Addrinfo.unix(path).connect(timeout: 2)
peer = server.accept
client.write("ping"); client.close_write
p peer.read, peer.write("pong!"), peer.close
p IO.select([client], nil, nil, 2)&.map(&:size), client.read_nonblock(100, exception: false), client.read_nonblock(100, exception: false)
client.close
p client.closed?
a, b = UNIXSocket.pair
p IO.select([a], nil, nil, 0.01), IO.select([a, b], nil, nil, 0.01), IO.select(nil, [a], nil, 1)&.map(&:size)
b << "x\n"
p IO.select([a, b], [b], nil, 1)&.map(&:size), a.gets, a.path
a.close; p b.read; b.close
# a worker that gets the server and a pipe's end as descriptors
own_r, own_w = IO.pipe
code = 'require "socket"; s = UNIXServer.for_fd(ARGV[0].to_i); o = IO.for_fd(ARGV[1].to_i); c = s.accept; c.write([c.read.upcase, ENV.key?("HOME"), ENV["KEEP"], Process.getpgrp == Process.pid, $stdin.read].inspect); c.close; o.read; exit 3'
pid = Process.spawn({ "KEEP" => "k", "PATH" => ENV["PATH"] }, ENV.fetch("MRBBC_TEST_RUBY", RbConfig.ruby), "--disable-gems", "-e", code, server.fileno.to_s, own_r.fileno.to_s,
                    server.fileno => server, own_r.fileno => own_r, :in => File::NULL, :close_others => true, :pgroup => true, :unsetenv_others => true)
server.close; own_r.close
p Process.waitpid(pid, Process::WNOHANG)
UNIXSocket.open(path) { |c| c.write("job"); c.close_write; p c.read }
own_w.close
Process.waitpid(pid)
p $?.exitstatus
begin; Process.spawn("/nonexistent/x", "1", pgroup: true); rescue Errno::ENOENT => e; p e.message; end
pid = Process.spawn("sleep", "9", pgroup: true)
p Process.kill("KILL", -pid), Process.wait2(pid)[1].termsig
File.unlink(path); Dir.rmdir(dir)
p IO::TimeoutError.superclass, Addrinfo.unix("/x").unix_path
File.write("/tmp/mrbbc_rl_sep.txt", "arbrc\nx"); p File.readlines("/tmp/mrbbc_rl_sep.txt", "r"), File.readlines("/tmp/mrbbc_rl_sep.txt", "r", chomp: true), File.readlines("/tmp/mrbbc_rl_sep.txt", 3), File.readlines("/tmp/mrbbc_rl_sep.txt", nil); File.delete("/tmp/mrbbc_rl_sep.txt")
