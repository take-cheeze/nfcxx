# Ractor of a closed program: each one is a forked process, so its heap is its own and it runs on its own processor. Compiled
# in front of a program that names Ractor that calls Ractor.new, after script_world/ractor_check.rb has checked the blocks it gives.
# Ruby of the closed world itself: no dynamic feature. docs/notes/mrbbc-ractor.md says what differs from CRuby's.
class Ractor
  class Error < ::RuntimeError; end
  class RemoteError < Error; end
  class ClosedError < ::StopIteration; end

  @made = [] # the ractors this process made: a new one closes their pipes, which it got with the fork
  @current = nil
  @inbox = nil # (this process's, when it is a ractor)

  def self.current = @current
  # (a ractor gets a copy of everything with the fork, so nothing needs marking)
  def self.make_shareable(object, copy: false) = object

  def self.receive
    raise ::NotImplementedError, "Ractor.receive in the main ractor is not supported" if @inbox.nil?
    begin
      ::Marshal.load(@inbox)
    rescue ::EOFError
      raise ClosedError, "The incoming-port is already closed"
    end
  end

  # In the new process: it is ractor, which reads its messages from inbox
  def self.__enter(ractor, inbox)
    i = 0
    while i < @made.size
      @made[i].__close
      i += 1
    end
    @made = []
    @current = ractor
    @inbox = inbox
  end

  def self.__made(ractor) = @made.push(ractor)

  attr_reader :name

  def initialize(*args, name: nil, &block)
    raise ::ArgumentError, "must be called with a block" if block.nil?
    @name = name
    inbox, @to = ::IO.pipe
    @from, out = ::IO.pipe
    @done = false
    @pid = nil
    @ok = false
    @result = nil
    @pid = Process.fork do
      __close
      ::Ractor.__enter(self, inbox)
      __run(out, args, &block)
    end
    inbox.close
    out.close
    ::Ractor.__made(self)
  end

  def __close
    @to.close unless @to.closed?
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

  def send(message, move: false)
    raise ClosedError, "The target ractor is already terminated" if @done
    begin
      ::Marshal.dump(message, @to)
    rescue ::Errno::EPIPE
      raise ClosedError, "The target ractor is already terminated"
    end
    self
  end

  def <<(message) = send(message)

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
      raise RemoteError, "thrown by remote Ractor."
    end
  end

  # (value, as CRuby before 3.5 names it)
  def take = value

  def __finish
    begin
      @ok, @result = ::Marshal.load(@from)
    rescue ::EOFError
      @ok = false
      @result = "the ractor ended without a value"
    end
    @done = true
    __close
    Process.wait(@pid)
  end
end
