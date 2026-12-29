# Ractor of a closed program: each one is a forked process, so its heap is its own and it runs on its own processor. Compiled
# in front of a program that calls Ractor.new or Ractor::Port.new, after script_world/ractor_check.rb has checked the blocks it
# gives. Ruby of the closed world itself: no dynamic feature. docs/notes/mrbbc-ractor.md says what differs from CRuby's.
class Ractor
  class Error < ::RuntimeError; end
  class ClosedError < ::StopIteration; end
  class IsolationError < ::ArgumentError; end
  class RemoteError < Error
    attr_reader :ractor

    def initialize(message = nil, ractor = nil)
      super(message)
      @ractor = ractor
    end
  end

  # A socket pair that one process reads, its owner, and any process that has the writing end writes. A second pair holds one
  # byte, which a writer takes for as long as it writes, so that messages of several writers stay whole. Descriptors go along
  # with a message (__mrbbc_sock 16 to 19), so a port may be sent in one, to a process that was forked before it was made.
  class Port
    MOST_PORTS = 40 # in one message: three descriptors each

    attr_reader :id

    # (__from: the id and the writing descriptors of a port that came in a message)
    def initialize(__from: nil)
      @closed = false
      @r = nil
      if __from.nil?
        @r, @w = __mrbbc_sock(16)
        @lock_r, @lock_w = __mrbbc_sock(16)
        __mrbbc_sock(17, @lock_w, "t", [])
        @id = ::Ractor.__id
      else
        @id = __from[0]
        @w, @lock_r, @lock_w = __from[1]
      end
      ::Ractor.__port(self)
    end

    def ==(other) = other.class == ::Ractor::Port && other.id == @id

    def send(object, move: false) = __post(object)
    def <<(object) = __post(object)

    def __post(object)
      raise ::Ractor::ClosedError, "The port was already closed" if @w.nil?
      found = []
      data = ::Marshal.dump([__strip(object, [], found), found.map { |at, port| [at, port.id] }])
      fds = []
      found.each { |_, port| port.__give(fds) }
      raise ::ArgumentError, "too many ports in one message" if found.size > MOST_PORTS
      token = __mrbbc_sock(18, @lock_r, 1)[0]
      begin
        __mrbbc_sock(17, @w, [data.bytesize, fds.size].pack("NN"), fds)
        __mrbbc_sock(17, @w, data, [])
      rescue ::Errno::EPIPE, ::Errno::ECONNRESET
        raise ::Ractor::ClosedError, "The port was already closed"
      ensure
        __mrbbc_sock(17, @lock_w, token, [])
      end
      self
    end

    # object with nil in place of every port of it, each noted in found as [its path, the port]. Arrays and the values of
    # Hashes are looked into, and copied only where they hold one.
    def __strip(object, path, found, seen = [])
      if ::Ractor::Port === object
        found << [path, object]
        return nil
      end
      return object unless ::Array === object || ::Hash === object
      i = 0
      while i < seen.size
        return object if seen[i].equal?(object)
        i += 1
      end
      seen.push(object)
      copy = nil
      keys = ::Array === object ? (0...object.size) : object.keys
      keys.each do |key|
        value = object[key]
        stripped = __strip(value, path + [key], found, seen)
        next if stripped.equal?(value)
        copy ||= object.dup
        copy[key] = stripped
      end
      seen.pop
      copy.nil? ? object : copy
    end

    def __give(fds)
      raise ::Ractor::ClosedError, "The port was already closed" if @w.nil?
      fds << @w << @lock_r << @lock_w
    end

    def receive
      ::Ractor.__wait([__fd])
      __take
    end

    def __fd
      raise ::Ractor::ClosedError, "The port was already closed" if @closed
      raise ::Ractor::Error, "only allowed from the creator Ractor of this port" if @r.nil?
      @r
    end

    def __take
      head = __mrbbc_sock(18, @r, 8)
      raise ::Ractor::ClosedError, "The port was already closed" if head.nil?
      size, = head[0].unpack("N")
      fds = head[1]
      object, ports = ::Marshal.load(__mrbbc_sock(18, @r, size)[0])
      i = 0
      while i < ports.size
        at, id = ports[i]
        port = ::Ractor.__named(id, fds[3 * i, 3])
        if at.empty?
          object = port
        else
          holder = object
          at[0...-1].each { |key| holder = holder[key] }
          holder[at.last] = port
        end
        i += 1
      end
      object
    end

    def __done? = false

    def close
      raise ::Ractor::Error, "closing port by other ractors is not allowed" if @r.nil? && !@closed
      @closed = true
      __disown
      self
    end

    def closed? = @closed

    # (in a process that does not own it: the reading end is the owner's alone, so that a write to a port nobody reads fails)
    def __disown
      __mrbbc_sock(19, @r) unless @r.nil?
      @r = nil
    end

    def __release
      return if @w.nil?
      __mrbbc_sock(19, @w)
      __mrbbc_sock(19, @lock_r)
      __mrbbc_sock(19, @lock_w)
      @w = nil
    end
  end

  @main = nil
  @current = nil
  @ports = [] # every port this process knows of
  @made = []  # the ractors this process made: a new one closes their result pipes, which it got with the fork
  @locals = {}
  @serial = 0
  # A pipe whose writing end only the main ractor holds: its end of file tells a waiting ractor that the program is over
  @life = nil
  @alive = nil

  def self.main
    if @main.nil?
      @life, @alive = ::IO.pipe
      @main = ::Ractor.new(__main: true)
      @current = @main
    end
    @main
  end

  def self.current
    main
    @current
  end

  def self.receive = current.default_port.receive

  # (a ractor gets a copy of everything with the fork, so nothing needs marking)
  def self.make_shareable(object, copy: false) = object

  def self.[](key) = @locals[key]

  def self.[]=(key, value)
    @locals[key] = value
  end

  # [the first of the ports and ractors to have something, what it has]
  def self.select(*sources)
    raise ::ArgumentError, "specify at least one ractor or port" if sources.empty?
    i = 0
    while i < sources.size
      return [sources[i], sources[i].value] if sources[i].__done?
      i += 1
    end
    source = sources[__wait(sources.map { |s| s.__fd })]
    [source, source.__take]
  end

  # The index of the first of the descriptors that can be read; a ractor whose program is over ends here
  def self.__wait(fds)
    all = @current.equal?(@main) ? fds : fds + [@life.fileno]
    writes = all.map { false }
    while true
      ready = __mrbbc_thread(4, all, writes, nil)
      i = 0
      while i < fds.size
        return i if ready[i]
        i += 1
      end
      exit! if all.size > fds.size && ready[fds.size]
    end
  end

  # A name no other port of the program has
  def self.__id
    @serial += 1
    "#{Process.pid}:#{@serial}"
  end

  # The port of a message: the one this process already has, or one made of the descriptors that came
  def self.__named(id, fds)
    i = 0
    while i < @ports.size
      if @ports[i].id == id
        fds.each { |fd| __mrbbc_sock(19, fd) }
        return @ports[i]
      end
      i += 1
    end
    ::Ractor::Port.new(__from: [id, fds])
  end

  def self.__port(port) = @ports.push(port)
  def self.__drop(port) = @ports.delete(port)

  # In the new process: it is ractor
  def self.__enter(ractor)
    @alive.close unless @alive.closed?
    mine = ractor.default_port
    i = 0
    while i < @ports.size
      @ports[i].__disown unless @ports[i].equal?(mine)
      i += 1
    end
    i = 0
    while i < @made.size
      @made[i].__forget
      i += 1
    end
    @made = []
    @locals = {}
    @current = ractor
  end

  def self.__made(ractor) = @made.push(ractor)

  attr_reader :name, :default_port

  def initialize(*args, name: nil, __main: false, &block)
    @name = name
    @done = __main # (the main ractor has no result to wait for)
    @ok = false
    @result = nil
    @pid = nil
    @from = nil
    if __main
      @default_port = ::Ractor::Port.new
      return
    end
    raise ::ArgumentError, "must be called with a block" if block.nil?
    ::Ractor.main
    @default_port = ::Ractor::Port.new
    @from, out = ::IO.pipe
    begin
      @pid = Process.fork do
        @from.close
        ::Ractor.__enter(self)
        __run(out, args, &block)
      end
    rescue ::SystemCallError, ::NotImplementedError
      # (no process to be had: its pipes go, and the error is the caller's)
      out.close
      __forget
      @default_port.__disown
      @default_port.__release
      ::Ractor.__drop(@default_port)
      raise
    end
    out.close
    @default_port.__disown
    ::Ractor.__made(self)
  end

  def __forget
    @from.close unless @from.closed?
  end

  def __run(out, args, &block)
    begin
      answer = [true, instance_exec(*args, &block)]
    rescue ::Exception => e
      answer = [false, "#{e.class}: #{e.message}"]
    end
    $stdout.flush
    begin
      ::Marshal.dump(answer, out)
    rescue ::TypeError, ::NotImplementedError => e
      ::Marshal.dump([false, "#{e.class}: #{e.message}"], out)
    end
    out.close
    exit! # (the at_exit blocks are the main ractor's)
  end

  def send(message, move: false) = __post(message)
  def <<(message) = __post(message)

  def __post(message)
    raise ClosedError, "The target ractor is already terminated" if @done && !equal?(::Ractor.main)
    @default_port.__post(message)
    self
  end

  def join
    __finish unless @done
    self
  end

  # What the block gave, once it has; its error as a RemoteError
  def value
    __finish unless @done
    return @result if @ok
    begin
      raise ::RuntimeError, @result
    rescue ::RuntimeError
      raise ::Ractor::RemoteError.new("thrown by remote Ractor.", self)
    end
  end

  # (value, as CRuby before 3.5 names it)
  def take = value

  # (for Ractor.select, as a port's)
  def __done? = @done && !@from.nil?
  def __take = value

  def __fd
    raise ::Ractor::Error, "only the creator of a ractor can wait for it" if @from.nil? || @from.closed?
    @from.fileno
  end

  def __finish
    ::Ractor.__wait([__fd])
    begin
      @ok, @result = ::Marshal.load(@from)
    rescue ::EOFError
      @ok = false
      @result = "the ractor ended without a value"
    end
    @done = true
    __forget
    @default_port.__release
    ::Ractor.__drop(@default_port)
    Process.wait(@pid)
  end
end
