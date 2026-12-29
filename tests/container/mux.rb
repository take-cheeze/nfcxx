# A server behind the relay, and clients that connect to the relay's socket, as the VM's programs do.
require "rbconfig"
require "tmpdir"
require "timeout"
require_relative "../../scripts/nfcxx-container-mux"

$failed = false
def check(name, ok)
  puts "#{ok ? 'ok  ' : 'FAIL'} #{name}"
  $failed ||= !ok
end

Dir.mktmpdir("mux") do |dir|
  target = File.join(dir, "target")
  inside = File.join(dir, "sub", "inside")
  server = UNIXServer.new(target)
  # reads to the end of the client's side, then answers: the half close has to cross the relay
  accepting = Thread.new do
    loop do
      socket = server.accept
      Thread.new do
        data = socket.read
        socket.write(data.reverse)
        socket.close
      end
    end
  end
  script = File.expand_path("../../scripts/nfcxx-container-mux.rb", __dir__)
  io = IO.popen([RbConfig.ruby, script, inside], "r+b")
  Timeout.timeout(60) do
    NfcxxMux.connect(target, io, io)
    check("the far end listens", File.socket?(inside))

    # a connection that is never read from must not stop the others
    stalled = UNIXSocket.new(inside)
    stalled.write("s" * (4 << 20))
    stalled.close_write

    clients = 8.times.map do |n|
      Thread.new do
        data = Random.new(n).bytes(1 << 20)
        socket = UNIXSocket.new(inside)
        writer = Thread.new do
          socket.write(data)
          socket.close_write
        end
        answer = socket.read
        writer.join
        socket.close
        answer == data.reverse
      end
    end
    check("8 connections at once, 1 MiB each way, beside a stalled one", clients.map(&:value).all?)
    check("the stalled connection's answer is whole", stalled.read == "s" * (4 << 20))

    accepting.kill.join
    server.close
    File.unlink(target)
    socket = UNIXSocket.new(inside)
    check("a target that is gone ends the connection", socket.read == "")
  end
  io.close
  check("the far end stops with the pipe", $?.success?)
end
exit($failed ? 1 : 0)
