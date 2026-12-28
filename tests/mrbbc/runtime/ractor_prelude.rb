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

  # A pipe that any process forked after it writes, and one reads: its owner. A second pipe holds one byte, which a writer
  # takes for as long as it writes, so that messages of several writers stay whole.
  class Port
    def initialize
      @r, @w = ::IO.pipe
      @lock_r, @lock_w = ::IO.pipe
      @lock_w.write("t")
      @closed = false
      ::Ractor.__port(self)
    end

    def send(object, move: false) = __post(object)
    def <<(object) = __post(object)

    def __post(object)
      raise ::Ractor::ClosedError, "The port was already closed" if @w.closed?
      data = ::Marshal.dump(object)
      token = @lock_r.read(1)
      begin
        @w.write(data)
      rescue ::Errno::EPIPE
        raise ::Ractor::ClosedError, "The port was already closed"
      ensure
        @lock_w.write(token)
      end
      self
    end

    def receive
      ::Ractor.__wait([__fd])
      __take
    end

    def __fd
      raise ::Ractor::ClosedError, "The port was already closed" if @closed
      raise ::Ractor::Error, "only allowed from the creator Ractor of this port" if @r.closed?
      @r.fileno
    end

    def __take = ::Marshal.load(@r)
    def __done? = false

    def close
      raise ::Ractor::Error, "closing port by other ractors is not allowed" if @r.closed? && !@closed
      @closed = true
      @r.close unless @r.closed?
      self
    end

    def closed? = @closed

    # (in a process that does not own it: the reading end is the owner's alone, so that a write to a port nobody reads fails)
    def __disown
      @r.close unless @r.closed?
    end

    def __release
      @w.close unless @w.closed?
      @lock_r.close unless @lock_r.closed?
      @lock_w.close unless @lock_w.closed?
    end
  end

  @main = nil
  @current = nil
  @ports = [] # every port this process knows of
  @made = []  # the ractors this process made: a new one closes their result pipes, which it got with the fork
  @locals = {}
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
