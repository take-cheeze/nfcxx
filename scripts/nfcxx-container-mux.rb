# Unix-socket connections carried over one pair of byte streams, for "nfcxx container" (docs/notes/container.md).
# A container cannot connect to a socket on the Mac, but "container exec -i" has a pipe each way. In the container,
# "ruby nfcxx-container-mux.rb PATH" listens on PATH and writes each connection to its stdout as frames; on the Mac,
# NfcxxMux.connect reads them and connects each one to the real socket.
require "socket"
require "fileutils"

module NfcxxMux
  OPEN = 0
  DATA = 1
  DONE = 2 # the sender has no more to write on this connection
  READY = 3

  # One end of the pipe pair and the connections it carries.
  class Link
    def initialize(reader, writer)
      @reader = reader.binmode
      @writer = writer.binmode
      # two locks: a write to a full pipe must not keep the reading thread from finding a queue
      @writing = Mutex.new
      @lock = Mutex.new
      @queues = {}
      @ends = {}
    end

    def frame(type, id, data = "".b)
      @writing.synchronize do
        @writer.write([type, id, data.bytesize].pack("CNN"), data)
        @writer.flush
      end
    end

    # nil at the end of the stream
    def read
      head = @reader.read(9)
      return nil if !head || head.bytesize < 9
      type, id, size = head.unpack("CNN")
      data = size > 0 ? @reader.read(size) : "".b
      return nil if !data || data.bytesize < size
      [type, id, data]
    end

    # A socket has a queue and a thread for each direction, so that one that stops reading does not stop the others.
    def attach(id, socket)
      queue = Queue.new
      @lock.synchronize do
        @queues[id] = queue
        @ends[id] = 0
      end
      Thread.new do
        begin
          while (data = queue.pop)
            socket.write(data)
          end
          socket.close_write
        rescue IOError, SystemCallError
          # the peer is gone
        end
        finish(id, socket)
      end
      Thread.new do
        begin
          loop { frame(DATA, id, socket.readpartial(65_536)) }
        rescue IOError, SystemCallError
          # the end of this direction, or the peer is gone
        end
        begin
          frame(DONE, id)
        rescue IOError, SystemCallError
          # the link is gone
        end
        finish(id, socket)
      end
    end

    def deliver(type, id, data)
      queue = @lock.synchronize { @queues[id] }
      return unless queue
      queue << (type == DATA ? data : nil)
    end

    private

    def finish(id, socket)
      last = @lock.synchronize do
        @ends[id] += 1
        @ends[id] == 2
      end
      return unless last
      @lock.synchronize do
        @queues.delete(id)
        @ends.delete(id)
      end
      socket.close unless socket.closed?
    end
  end

  # The container's end: listen on path until the other end closes the pipe.
  def self.listen(path, reader, writer)
    link = Link.new(reader, writer)
    FileUtils.mkdir_p(File.dirname(path))
    File.unlink(path) if File.socket?(path)
    server = UNIXServer.new(path)
    link.frame(READY, 0)
    acceptor = Thread.new do
      id = 0
      loop do
        socket = server.accept
        id += 1
        link.frame(OPEN, id)
        link.attach(id, socket)
      end
    end
    while (type, id, data = link.read)
      link.deliver(type, id, data)
    end
    acceptor.kill
    server.close
  end

  # The Mac's end: returns once the other end listens; a thread then connects each of its connections to target.
  def self.connect(target, reader, writer)
    link = Link.new(reader, writer)
    first = link.read
    raise "the socket relay in the container did not start" unless first && first[0] == READY
    Thread.new do
      while (type, id, data = link.read)
        if type == OPEN
          begin
            link.attach(id, UNIXSocket.new(target))
          rescue SystemCallError => e
            warn "nfcxx container: cannot connect to #{target}: #{e.message}"
            link.frame(DONE, id)
          end
        else
          link.deliver(type, id, data)
        end
      end
    rescue IOError, SystemCallError
      # the pipe was closed: the command has ended
    end
  end
end

NfcxxMux.listen(ARGV.fetch(0), $stdin, $stdout) if $PROGRAM_NAME == __FILE__
