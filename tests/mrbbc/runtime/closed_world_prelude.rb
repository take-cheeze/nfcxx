# frozen_string_literal: true

# The closed world's Ruby prelude: the methods of CRuby's core that a closed program (every source compiled in) answers in
# Ruby. It is compiled FIRST (scripts/mrbbc-gem-sources.rb puts it at the head of the source list; --no-prelude leaves it
# out), so a program's own method of the same name can `super` into it (the lowering's native handling of these names does
# not give `super` a method to reach), and so a builtin that is only ever a Ruby one-liner need not be written in C.
# CRuby itself must NOT load this file: its own core has the real methods (scripts/mrbbc-eval-units.rb discover without
# --interp skips it).

class Module
  # nothing is left to load: every source is compiled in, and `require` is a no-op, so an autoload never has a file to
  # fetch. ActiveSupport::Autoload#autoload calls `super` into this one.
  def autoload(_name, _path) = nil

  def autoload?(_name, _inherit = true) = nil
end

class Object
  # Kernel#autoload (a plain `autoload :A, 'a'` at the top level or in a method) is private
  private def autoload(_name, _path) = nil

  private def autoload?(_name, _inherit = true) = nil
end

# rbconfig.rb is the host's (generated at the CRuby build), so no source list holds it; ActiveSupport reads
# RbConfig::CONFIG["libdir"] at load time (Deprecation::Reporting). The closed world has no installation: these are the
# keys a library reads, with the values of a Linux host.
module RbConfig
  CONFIG = {
    "host_os" => "linux", "target_os" => "linux", "arch" => "x86_64-linux", "ruby_version" => "3.4.0", "MAJOR" => "3",
    "MINOR" => "4", "TEENY" => "0", "libdir" => "/usr/local/lib", "bindir" => "/usr/local/bin", "EXEEXT" => "",
    "ruby_install_name" => "ruby", "RUBY_INSTALL_NAME" => "ruby", "DLEXT" => "so"
  }.freeze

  def self.ruby = File.join(CONFIG["bindir"], CONFIG["ruby_install_name"] + CONFIG["EXEEXT"])
end

# ObjectSpace::WeakMap (ActiveSupport::DescendantsTracker::WeakSet < it): the closed world's objects live as long as the
# program (the collector keeps the map's keys), so a map that holds its keys by identity is the same to a program that
# never lets a key go. Not a collector-aware weak table.
module ObjectSpace
  class WeakMap
    include Enumerable

    def initialize = @map = {}.compare_by_identity

    def []=(key, value)
      @map[key] = value
    end

    def [](key) = @map[key]

    def key?(key) = @map.key?(key)
    alias_method :include?, :key?
    alias_method :member?, :key?

    def delete(key)
      return @map.delete(key) if @map.key?(key)
      block_given? ? yield(key) : nil
    end

    def keys = @map.keys
    def values = @map.values
    def size = @map.size
    alias_method :length, :size

    def each(&block)
      return to_enum(:each) unless block
      @map.each(&block)
      self
    end
    alias_method :each_pair, :each

    def each_key(&block)
      @map.each_key(&block)
      self
    end

    def each_value(&block)
      @map.each_value(&block)
      self
    end

    def inspect = "#<#{self.class}:0x0 size=#{size}>"
  end
end

# psych.so's classes (the C part of Psych, over libyaml): psych's Ruby files name them at load (Psych::Parser::ANY in
# nodes/stream.rb, `class Emitter < Psych::Handler`, the visitors' bases) and psych.rb reads LIBYAML_VERSION. Nothing at load
# parses or dumps a document, so the classes exist and the entry points that need libyaml raise NotImplementedError (the
# closed world has no libyaml; a program that loads YAML needs the extension linked: docs/notes/discourse-closed-world-audit.md).
module Psych
  LIBYAML_VERSION = "0.2.5"

  def self.libyaml_version = [0, 2, 5]

  class Handler
  end

  class Parser
    ANY = 0
    UTF8 = 1
    UTF16LE = 2
    UTF16BE = 3

    def _native_parse(_handler, _yaml, _path)
      raise NotImplementedError, "Psych::Parser#parse needs libyaml, which the closed world does not link"
    end

    def mark = raise(NotImplementedError, "Psych::Parser#mark needs libyaml")
  end

  class Emitter < Handler
    def initialize(_io, _options = nil)
      raise NotImplementedError, "Psych::Emitter needs libyaml, which the closed world does not link"
    end
  end

  class ClassLoader
    private

    # the C part's path2class: the class or module the path names
    def path2class(path)
      path.to_s.split("::").inject(Object) { |scope, name| scope.const_get(name) }
    end
  end

  module Visitors
    class Visitor
    end

    class ToRuby < Visitor
      private

      def build_exception(klass, message)
        klass.allocate.tap { |e| e.send(:initialize, message) }
      end
    end

    class YAMLTree < Visitor
      private

      def private_iv_get(target, prop)
        target.instance_variable_get(:"@#{prop}")
      end
    end
  end
end

# Thread.each_caller_location (Ruby 3.2+; ActiveSupport::BacktraceCleaner picks its implementation by its arity): the frames
# caller_locations has, which are the one stand-in frame of a closed program
def Thread.each_caller_location
  caller_locations(2, 1).each { |location| yield location }
  nil
end

# Thread variables (i18n and concurrent-ruby keep their state in them): one table a thread, which a closed program has one of,
# shared by its fibers, apart from Thread#[]
class Thread
  def thread_variable_get(name)
    @thread_variables && @thread_variables[thread_variable_name(name)]
  end

  def thread_variable_set(name, value)
    (@thread_variables ||= {})[thread_variable_name(name)] = value
  end

  def thread_variable?(name)
    !thread_variable_get(name).nil?
  end

  def thread_variables
    @thread_variables ? @thread_variables.keys : []
  end

  private

  def thread_variable_name(name)
    return name if name.is_a?(Symbol)
    raise TypeError, "#{name.inspect} is not a symbol nor a string" unless name.is_a?(String)

    name.to_sym
  end
end

# TCP client sockets: the part of socket.so (left out of a closed program's sources) that Discourse's clients use (redis-client,
# net-http, net-imap, net-pop, excon), over the runtime's mrbbc_sock. No servers, no UDP or Unix sockets and no TLS (OpenSSL is
# a native extension); name resolution blocks without a time limit (resolv_timeout is not kept). A host runtime only.
class SocketError < StandardError
end

class IO
  module WaitReadable
  end

  module WaitWritable
  end

  class EAGAINWaitReadable < Errno::EAGAIN
    include WaitReadable
  end

  class EAGAINWaitWritable < Errno::EAGAIN
    include WaitWritable
  end
end

class Addrinfo
  attr_reader :ip_address, :ip_port

  def self.tcp(host, port)
    getaddrinfo(host, port).first
  end

  def self.getaddrinfo(nodename, service, family = nil, socktype = nil, protocol = nil, flags = nil, timeout: nil)
    ips = __mrbbc_sock(0, nodename.to_s)
    raise SocketError, "getaddrinfo: Name or service not known" unless ips
    ips.map { |ip| new(ip, service.to_i) }
  end

  def initialize(ip_address, ip_port)
    @ip_address = ip_address
    @ip_port = ip_port
  end

  def afamily = @ip_address.include?(":") ? 10 : 2
  def ipv6? = afamily == 10
  def ipv4? = afamily == 2

  def connect(timeout: nil)
    socket = Socket.__open(__mrbbc_sock(1, @ip_address, @ip_port, timeout))
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end
end

class BasicSocket
  attr_accessor :autoclose, :sync

  def self.__open(fd)
    socket = allocate
    socket.__adopt(fd)
    socket
  end

  def __adopt(fd)
    @fd = fd
    @rbuf = "".b
    @sync = true
    @autoclose = true
    self
  end

  def fileno
    __check
    @fd
  end

  def closed? = @fd.nil?
  def to_io = self
  def binmode = self
  def flush = self

  def close
    return if @fd.nil?
    fd = @fd
    @fd = nil
    __mrbbc_sock(4, fd)
    nil
  end

  def __check
    raise IOError, "closed stream" if @fd.nil?
  end

  def wait_readable(timeout = nil)
    __check
    return self unless @rbuf.empty?
    __mrbbc_sock(5, @fd, false, timeout) ? self : nil
  end

  def wait_writable(timeout = nil)
    __check
    __mrbbc_sock(5, @fd, true, timeout) ? self : nil
  end

  def setsockopt(level, option = nil, value = nil)
    __check
    level = __level(level)
    __mrbbc_sock(6, @fd, level, __option(level, option), value == true ? 1 : value == false ? 0 : value.to_i)
    0
  end

  def __level(level)
    case level.to_s
    when "SOL_SOCKET", "SOCKET" then 1
    when "IPPROTO_TCP", "TCP" then 6
    else level.to_i
    end
  end

  # (Linux's numbers)
  def __option(level, option)
    case option.to_s
    when "SO_KEEPALIVE", "KEEPALIVE" then 9
    when "SO_REUSEADDR", "REUSEADDR" then 2
    when "TCP_NODELAY", "NODELAY" then 1
    when "TCP_KEEPIDLE", "KEEPIDLE" then 4
    when "TCP_KEEPINTVL", "KEEPINTVL" then 5
    when "TCP_KEEPCNT", "KEEPCNT" then 6
    else option.to_i
    end
  end

  # the next bytes: nil at the end, :wait when none have come
  def __recv(size)
    __check
    return __mrbbc_sock(2, @fd, size) if @rbuf.empty?
    data = @rbuf.byteslice(0, size)
    @rbuf = @rbuf.byteslice(data.bytesize, @rbuf.bytesize - data.bytesize)
    data
  end

  def read_nonblock(size, buffer = nil, exception: true)
    data = __recv(size)
    if data == :wait
      raise IO::EAGAINWaitReadable, "Resource temporarily unavailable - read would block" if exception
      return :wait_readable
    end
    if data.nil?
      raise EOFError, "end of file reached" if exception
      return nil
    end
    buffer ? buffer.replace(data) : data
  end

  def write_nonblock(string, exception: true)
    __check
    sent = __mrbbc_sock(3, @fd, string.to_s)
    return sent unless sent == :wait
    raise IO::EAGAINWaitWritable, "Resource temporarily unavailable - write would block" if exception
    :wait_writable
  end

  def readpartial(size, buffer = nil)
    data = __recv(size)
    while data == :wait
      wait_readable
      data = __recv(size)
    end
    raise EOFError, "end of file reached" if data.nil?
    buffer ? buffer.replace(data) : data
  end

  def read(size = nil, buffer = nil)
    result = "".b
    until size && result.bytesize >= size
      data = __recv(size ? size - result.bytesize : 16384)
      break if data.nil?
      data == :wait ? wait_readable : result << data
    end
    buffer&.replace(result)
    return nil if size && size > 0 && result.empty?
    buffer || result
  end

  def gets(separator = "\n", limit = nil, chomp: false)
    __check
    mark = separator.to_s.b
    at = @rbuf.index(mark)
    until at || (limit && @rbuf.bytesize >= limit)
      data = __mrbbc_sock(2, @fd, 16384)
      break if data.nil?
      if data == :wait
        __mrbbc_sock(5, @fd, false, nil)
      else
        @rbuf = @rbuf + data
        at = @rbuf.index(mark)
      end
    end
    return nil if @rbuf.empty?
    size = at ? at + mark.bytesize : @rbuf.bytesize
    size = limit if limit && limit < size
    line = __recv(size)
    chomp ? line.chomp(separator) : line
  end

  def readline(separator = "\n", limit = nil, chomp: false)
    gets(separator, limit, chomp: chomp) || raise(EOFError, "end of file reached")
  end

  def eof?
    __check
    return false unless @rbuf.empty?
    loop do
      data = __mrbbc_sock(2, @fd, 1)
      return true if data.nil?
      if data == :wait
        __mrbbc_sock(5, @fd, false, nil)
      else
        @rbuf = data
        return false
      end
    end
  end

  def write(*strings)
    __check
    total = 0
    strings.each do |string|
      string = string.to_s.b
      done = 0
      while done < string.bytesize
        sent = __mrbbc_sock(3, @fd, string.byteslice(done, string.bytesize - done))
        sent == :wait ? wait_writable : done += sent
      end
      total += done
    end
    total
  end

  def <<(string)
    write(string)
    self
  end

  # a connected socket, as CRuby's
  def connect_nonblock(address = nil, exception: true)
    __check
    raise Errno::EISCONN, "Socket is already connected" if exception
    0
  end
end

class IPSocket < BasicSocket
end

class Socket < BasicSocket
  AF_UNSPEC = 0
  AF_INET = 2
  AF_INET6 = 10
  SOCK_STREAM = 1
  SOL_SOCKET = 1
  SO_REUSEADDR = 2
  SO_KEEPALIVE = 9
  IPPROTO_TCP = 6
  TCP_NODELAY = 1
  TCP_KEEPIDLE = 4
  TCP_KEEPINTVL = 5
  TCP_KEEPCNT = 6

  def self.tcp(host, port, local_host = nil, local_port = nil, connect_timeout: nil, resolv_timeout: nil, open_timeout: nil, fast_fallback: true)
    raise NotImplementedError, "a local address for a socket is not supported" if local_host || local_port
    last = nil
    socket = nil
    Addrinfo.getaddrinfo(host, port).each do |address|
      begin
        socket = address.connect(timeout: connect_timeout || open_timeout)
        break
      rescue SystemCallError => e
        last = e
      end
    end
    raise last unless socket
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end
end

class TCPSocket < IPSocket
  def self.for_fd(fd) = __open(fd)

  def self.open(host, port, local_host = nil, local_port = nil, connect_timeout: nil, open_timeout: nil)
    socket = __open(Socket.tcp(host, port, local_host, local_port, connect_timeout: connect_timeout || open_timeout).fileno)
    return socket unless block_given?
    begin
      yield socket
    ensure
      socket.close unless socket.closed?
    end
  end

  def self.new(host, port, local_host = nil, local_port = nil, connect_timeout: nil, open_timeout: nil)
    self.open(host, port, local_host, local_port, connect_timeout: connect_timeout, open_timeout: open_timeout)
  end
end

# StringIO: an IO over a String (Logger, ActiveSupport::Gzip::Stream < StringIO, Marshal and cache coders). The runtime has none;
# this is the closed program's, in Ruby. Bytes and characters are both counted in characters of the String's own encoding
# (the byte-exact forms read the bytes), and one thread uses it.
class StringIO
  include Enumerable

  attr_accessor :lineno

  def self.open(*args)
    io = new(*args)
    return io unless block_given?
    begin
      yield io
    ensure
      io.close unless io.closed?
    end
  end

  def initialize(string = nil, mode = nil)
    @string = string.nil? ? +"" : string
    @mode = mode
    @pos = 0
    @lineno = 0
    @closed_read = false
    @closed_write = false
    @pos = @string.bytesize if mode.is_a?(String) && mode.start_with?("a")
    @string.replace("") if mode.is_a?(String) && mode.start_with?("w")
  end

  def string = @string

  def string=(value)
    @string = value
    @pos = 0
    @lineno = 0
    value
  end

  def pos = @pos
  alias tell pos

  def pos=(value)
    raise Errno::EINVAL, "Invalid argument" if value < 0
    @pos = value
  end

  def rewind
    @pos = 0
    @lineno = 0
    0
  end

  def seek(offset, whence = 0)
    case whence
    when 0, :SET then @pos = offset
    when 1, :CUR then @pos += offset
    when 2, :END then @pos = @string.bytesize + offset
    end
    0
  end

  def eof? = @pos >= @string.bytesize
  alias eof eof?

  def size = @string.bytesize
  alias length size

  def close
    @closed_read = @closed_write = true
    nil
  end

  def close_read
    @closed_read = true
    nil
  end

  def close_write
    @closed_write = true
    nil
  end

  def closed? = @closed_read && @closed_write
  def closed_read? = @closed_read
  def closed_write? = @closed_write
  def sync = true
  def sync=(value)
    value
  end
  def flush = self
  def fsync = 0
  def fileno = nil
  def tty? = false
  alias isatty tty?
  def binmode = self
  def set_encoding(*) = self
  def external_encoding = @string.encoding
  def internal_encoding = nil
  def pid = nil

  def read(length = nil, outbuf = nil)
    raise IOError, "not opened for reading" if @closed_read
    bytes = @string.bytesize
    if length.nil?
      data = @pos >= bytes ? +"" : @string.byteslice(@pos, bytes - @pos)
      @pos = bytes
    else
      return(length == 0 ? +"" : nil) if @pos >= bytes && length != 0
      data = @string.byteslice(@pos, length) || +""
      @pos += data.bytesize
      data = data.b
    end
    outbuf ? outbuf.replace(data) : data
  end

  def pread(length, offset)
    @string.byteslice(offset, length).b
  end

  def read_nonblock(length, outbuf = nil, exception: true)
    data = read(length, outbuf)
    raise EOFError, "end of file reached" if data.nil? && exception
    data
  end
  alias readpartial read_nonblock
  alias sysread read_nonblock

  def getc
    raise IOError, "not opened for reading" if @closed_read
    return nil if @pos >= @string.bytesize
    lead = @string.getbyte(@pos)
    width = @string.encoding == Encoding::UTF_8 ? (lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4) : 1
    ch = @string.byteslice(@pos, width).force_encoding(@string.encoding)
    @pos += ch.bytesize
    ch
  end

  def getbyte
    raise IOError, "not opened for reading" if @closed_read
    return nil if @pos >= @string.bytesize
    byte = @string.getbyte(@pos)
    @pos += 1
    byte
  end

  def readchar = getc || raise(EOFError, "end of file reached")
  def readbyte = getbyte || raise(EOFError, "end of file reached")

  def ungetc(char)
    return nil if char.nil?
    char = char.chr if char.is_a?(Integer)
    ungetbyte_string(char)
  end

  def ungetbyte(byte)
    return nil if byte.nil?
    ungetbyte_string(byte.is_a?(Integer) ? (byte & 0xff).chr : byte)
  end

  def each_char
    return to_enum(:each_char) unless block_given?
    while (ch = getc)
      yield ch
    end
    self
  end

  def each_byte
    return to_enum(:each_byte) unless block_given?
    while (byte = getbyte)
      yield byte
    end
    self
  end

  def gets(separator = $/, limit = nil, chomp: false)
    raise IOError, "not opened for reading" if @closed_read
    if separator.is_a?(Integer)
      limit = separator
      separator = $/
    end
    return nil if @pos >= @string.bytesize
    rest = @string.byteslice(@pos, @string.bytesize - @pos)
    if separator.nil?
      line = rest
    elsif separator.empty?
      stop = rest.index(/\n\n+/)
      line = stop ? rest[0, stop] + "\n\n" : rest
      consumed = stop ? rest[/\A.*?\n\n+/m].bytesize : rest.bytesize
    else
      stop = rest.index(separator)
      line = stop ? rest[0, stop + separator.length] : rest
    end
    line = line.byteslice(0, limit) if limit && limit >= 0 && line.bytesize > limit
    @pos += consumed || line.bytesize
    @lineno += 1
    line = line.chomp(separator) if chomp && separator && !separator.empty?
    line
  end

  def readline(separator = $/, limit = nil, chomp: false) = gets(separator, limit, chomp: chomp) || raise(EOFError, "end of file reached")

  def each_line(separator = $/, limit = nil, chomp: false)
    return to_enum(:each_line, separator, limit, chomp: chomp) unless block_given?
    while (line = gets(separator, limit, chomp: chomp))
      yield line
    end
    self
  end
  alias each each_line

  def readlines(separator = $/, limit = nil, chomp: false)
    lines = []
    while (line = gets(separator, limit, chomp: chomp))
      lines << line
    end
    lines
  end

  def write(*objects)
    raise IOError, "not opened for writing" if @closed_write
    total = 0
    objects.each do |object|
      data = object.to_s
      next if data.empty?
      @pos = @string.bytesize if @mode.is_a?(String) && @mode.start_with?("a")
      bytes = @string.bytesize
      if @pos >= bytes
        @string << ("\0" * (@pos - bytes)) if @pos > bytes
        @string << data
      else
        head = @string.byteslice(0, @pos)
        tail = @string.byteslice(@pos + data.bytesize, bytes) || +""
        @string.replace(head + data + tail)
      end
      @pos += data.bytesize
      total += data.bytesize
    end
    total
  end
  alias syswrite write
  alias write_nonblock write

  def <<(object)
    write(object)
    self
  end

  def print(*objects)
    objects.each { |object| write(object.to_s) }
    nil
  end

  def printf(format, *args)
    write(format % args)
    nil
  end

  def putc(object)
    write(object.is_a?(Integer) ? (object & 0xff).chr : object.to_s[0])
    object
  end

  def puts(*objects)
    write("\n") if objects.empty?
    objects.each do |object|
      if object.is_a?(Array)
        object.flatten.each { |item| puts(item) }
      else
        line = object.to_s
        write(line)
        write("\n") unless line.end_with?("\n")
      end
    end
    nil
  end

  def truncate(length)
    if length < @string.bytesize
      @string.replace(@string.byteslice(0, length))
    else
      @string << ("\0" * (length - @string.bytesize))
    end
    0
  end

  def reopen(string = +"", mode = nil)
    initialize(string, mode)
    self
  end

  def inspect = "#<StringIO:0x#{object_id.to_s(16)}>"

  private

  def ungetbyte_string(text)
    text = text.to_s
    if @pos >= text.bytesize
      @pos -= text.bytesize
      @string.replace(@string.byteslice(0, @pos) + text + (@string.byteslice(@pos + text.bytesize, @string.bytesize) || +""))
    else
      @string.replace(text + @string.byteslice(@pos, @string.bytesize))
      @pos = 0
    end
    nil
  end
end

# Timeout (timeout.rb is left out of the sources: it needs a watcher Thread, a Mutex and a ConditionVariable). A closed program
# is one thread, so the block runs to its end: the limit is not enforced.
module Timeout
  VERSION = "0.6.1"

  class ExitException < Exception; end

  class Error < RuntimeError
    def self.handle_timeout(message) = raise(self, message)
  end

  def self.timeout(sec, klass = nil, message = nil, &block)
    return yield(sec) if sec.nil? || sec == 0
    raise ArgumentError, "Timeout sec must be a non-negative number" if sec.is_a?(Numeric) && sec < 0
    yield(sec)
  end

  def timeout(*args, &block) = Timeout.timeout(*args, &block)
  private :timeout
end

# LoadError of a feature the CRuby run that made the source list could not load (MRBBC_MISSING_FEATURES, which
# scripts/mrbbc-gem-sources.rb writes): `require` raises it for those names, as CRuby did
class ScriptError < Exception; end unless defined?(ScriptError)
class LoadError < ScriptError
  def path = message.sub("cannot load such file -- ", "")
end

# ConditionVariable: a closed program is one thread, so a wait has nothing to wait for (it returns at once) and signal and
# broadcast wake nobody (concurrent-ruby's lockable objects create one)
class ConditionVariable
  def wait(mutex, timeout = nil) = self
  def signal = self
  def broadcast = self
  def marshal_dump = raise(TypeError, "can't dump #{self.class}")
end

# Gem: rubygems itself is not in a closed program; the list has rubygems/version.rb (Gem::Version) after the prelude, which
# gems compare versions with at load (`Gem::Version.new(JSON::VERSION) >= Gem::Version.new("2.15.2")`)
module Gem
end

# Marshal: the runtime has none (mruby-marshal is a C gem it does not link): the constant exists, so a gem that lists it
# (ActiveSupport::Messages::Metadata's ENVELOPE_SERIALIZERS) loads, and a dump or a load raises NotImplementedError
module Marshal
  MAJOR_VERSION = 4
  MINOR_VERSION = 8

  def self.dump(object, *args) = raise(NotImplementedError, "Marshal.dump is not in a closed program")
  def self.load(source, *args) = raise(NotImplementedError, "Marshal.load is not in a closed program")
  class << self
    alias restore load
  end
end

# OpenSSL: the runtime has no libcrypto. The constants a gem names at load exist (ActiveSupport::MessageEncryptor rescues
# OpenSSL::Cipher::CipherError, KeyGenerator reads OpenSSL::Digest), and any use of a cipher, a digest or an HMAC raises
# NotImplementedError
module OpenSSL
  class OpenSSLError < StandardError; end

  class Cipher
    class CipherError < OpenSSLError; end

    def self.new(*) = raise(NotImplementedError, "OpenSSL::Cipher is not in a closed program")
  end

  class Digest
    def self.new(*) = raise(NotImplementedError, "OpenSSL::Digest is not in a closed program")
  end

  class HMAC
    def self.new(*) = raise(NotImplementedError, "OpenSSL::HMAC is not in a closed program")
  end

  module PKCS5
    def self.pbkdf2_hmac(*) = raise(NotImplementedError, "OpenSSL::PKCS5 is not in a closed program")
  end

  VERSION = "0.0.0"
  OPENSSL_VERSION = "closed program"
end
