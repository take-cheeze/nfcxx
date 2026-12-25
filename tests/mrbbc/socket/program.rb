# The closed-world prelude's TCP client sockets against CRuby's socket library; PORT is the test server's (mrbbc_socket.rb).
def talk(port)
  Socket.tcp("127.0.0.1", port, connect_timeout: 5) do |s|
    s.setsockopt(:SOL_SOCKET, :SO_KEEPALIVE, true)
    p s.wait_readable(5) && true
    p s.gets, s.readline(chomp: true)
    s.write("ping\r\n", "x" * 3)
    p s.read(4), s.readpartial(100)
    r = s.read_nonblock(10, exception: false)
    p r
    s << "bye"
    p s.read
    p s.eof?, s.closed?
  end
  s = TCPSocket.new("localhost", port)
  p s.wait(IO::READABLE, 5), s.wait(IO::WRITABLE, 1), s.wait(IO::WRITABLE | IO::PRIORITY, 1)
  p s.gets
  # another socket object of the descriptor, which does not own it (pg's of a libpq connection)
  other = BasicSocket.for_fd(s.fileno)
  other.autoclose = false
  p other.class, other.close, other.closed?
  p s.gets
  p s.wait(IO::READABLE, 0.01), s.wait(0.01)
  s.close
  p s.closed?
  begin
    s.read
  rescue IOError => e
    p e.message
  end
  begin
    Socket.tcp("127.0.0.1", 1) # nothing listens there
  rescue Errno::ECONNREFUSED => e
    p e.class
  end
end
talk(PORT)
