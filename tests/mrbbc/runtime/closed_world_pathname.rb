# frozen_string_literal: true

# Pathname for a closed world that loads pathname.rb. CRuby 4.0 has the class built in, and pathname.rb only adds find, rmtree and
# mktmpdir to it; the runtime's own Pathname answers about twenty of its methods. This file reopens it for the others, and a source
# list puts it right after the prelude (closed_world_prelude.rb). The calls of File and Dir spell their arguments out: the lowering binds
# those by their count. Not here: sysopen, lutime, lchmod, lchown, birthtime.
class Pathname
  SEPARATOR_LIST = "/"
  SEPARATOR_PAT = /\//
  private_constant :SEPARATOR_LIST

  def self.getwd = new(Dir.getwd)
  def self.pwd = new(Dir.getwd)

  def self.glob(pattern, flags = 0, base: nil)
    found = (base ? Dir.glob(pattern, base: base) : Dir.glob(pattern, flags)).map { |path| new(path) }
    return found unless block_given?

    found.each { |path| yield path }
    nil
  end

  def initialize(path)
    unless path.is_a?(String)
      path = path.to_path if path.respond_to?(:to_path)
      path = path.to_str if !path.is_a?(String) && path.respond_to?(:to_str)
      raise TypeError, "Pathname.new requires a String, #to_path or #to_str" unless path.is_a?(String)
    end
    raise ArgumentError, "path name contains null byte" if path.include?("\0")

    @path = path.dup
  end

  attr_reader :path
  protected :path

  def to_s = @path.dup
  def to_path = @path.dup
  def inspect = "#<#{self.class}:#{@path}>"
  def hash = @path.hash

  def ==(other) = other.is_a?(Pathname) && @path == other.to_s
  def ===(other) = self == other
  def eql?(other) = self == other

  def <=>(other)
    return nil unless other.is_a?(Pathname)

    @path.tr("/", "\0") <=> other.to_s.tr("/", "\0")
  end

  def freeze
    super
    @path.freeze
    self
  end

  def sub(pattern, *replacement, &block)
    self.class.new(block ? @path.sub(pattern, &block) : @path.sub(pattern, replacement.fetch(0)))
  end

  def sub_ext(replacement)
    ext = File.extname(@path)
    self.class.new(@path[0, @path.length - ext.length] + replacement)
  end

  # Names only

  def absolute? = @path.start_with?("/")
  def relative? = !absolute?
  def root? = !@path.empty? && @path.delete("/").empty?
  def basename(suffix = "") = self.class.new(suffix.empty? ? File.basename(@path) : File.basename(@path, suffix))
  def dirname = self.class.new(File.dirname(@path))
  def extname = File.extname(@path)
  def expand_path(dir = nil) = self.class.new(dir ? File.expand_path(@path, dir) : File.expand_path(@path))
  def split = File.split(@path).map { |part| self.class.new(part) }
  def fnmatch(pattern, flags = 0) = File.fnmatch(pattern, @path, flags)
  def fnmatch?(pattern, flags = 0) = File.fnmatch?(pattern, @path, flags)
  def parent = self + ".."

  def cleanpath(consider_symlink = false)
    consider_symlink ? cleanpath_conservative : cleanpath_aggressive
  end

  def +(other)
    other = Pathname.new(other) unless other.is_a?(Pathname)
    Pathname.new(plus(@path, other.to_s))
  end

  def /(other) = self + other

  def join(*args)
    return self if args.empty?

    result = args.pop
    result = Pathname.new(result) unless result.is_a?(Pathname)
    return result if result.absolute?

    args.reverse_each do |arg|
      arg = Pathname.new(arg) unless arg.is_a?(Pathname)
      result = arg + result
      return result if result.absolute?
    end
    self + result
  end

  def each_filename(&block)
    return to_enum(:each_filename) unless block

    split_names(@path)[1].each(&block)
    nil
  end

  def ascend
    return to_enum(:ascend) unless block_given?

    path = @path
    yield self
    while (parts = chop_basename(path))
      path = parts[0]
      break if path.empty?

      yield self.class.new(del_trailing_separator(path))
    end
    nil
  end

  def descend
    return to_enum(:descend) unless block_given?

    paths = []
    ascend { |path| paths << path }
    paths.reverse_each { |path| yield path }
    nil
  end

  def relative_path_from(base_directory)
    base_directory = self.class.new(base_directory) unless base_directory.is_a?(Pathname)
    dest_prefix, dest_names = split_names(cleanpath.to_s)
    base = base_directory.cleanpath.to_s
    base_prefix, base_names = split_names(base)
    dest_names.delete(".")
    base_names.delete(".")
    unless same_paths?(dest_prefix, base_prefix)
      raise ArgumentError, "different prefix: #{dest_prefix.inspect} and #{base.inspect}"
    end

    while !dest_names.empty? && !base_names.empty? && same_paths?(dest_names.first, base_names.first)
      dest_names.shift
      base_names.shift
    end
    raise ArgumentError, "base_directory has ..: #{base.inspect}" if base_names.include?("..")

    names = base_names.map { ".." } + dest_names
    Pathname.new(names.empty? ? "." : File.join(*names))
  end

  # The file

  def exist? = File.exist?(@path)
  def file? = File.file?(@path)
  def directory? = File.directory?(@path)
  def symlink? = File.symlink?(@path)
  def readable? = File.readable?(@path)
  def writable? = File.writable?(@path)
  def executable? = File.executable?(@path)
  def readable_real? = File.readable_real?(@path)
  def writable_real? = File.writable_real?(@path)
  def executable_real? = File.executable_real?(@path)
  def world_readable? = File.world_readable?(@path)
  def world_writable? = File.world_writable?(@path)
  def owned? = File.owned?(@path)
  def grpowned? = File.grpowned?(@path)
  def pipe? = File.pipe?(@path)
  def socket? = File.socket?(@path)
  def blockdev? = File.blockdev?(@path)
  def chardev? = File.chardev?(@path)
  def setuid? = File.setuid?(@path)
  def setgid? = File.setgid?(@path)
  def sticky? = File.sticky?(@path)
  def size = File.size(@path)
  def size? = File.size?(@path)
  def zero? = File.zero?(@path)
  def empty? = File.directory?(@path) ? Dir.empty?(@path) : File.empty?(@path)
  def ftype = File.ftype(@path)
  def stat = File.stat(@path)
  def lstat = File.lstat(@path)
  def atime = File.atime(@path)
  def ctime = File.ctime(@path)
  def mtime = File.mtime(@path)

  def realpath(dir = nil) = self.class.new(dir ? File.realpath(@path, dir) : File.realpath(@path))
  def realdirpath(dir = nil) = self.class.new(dir ? File.realdirpath(@path, dir) : File.realdirpath(@path))
  def readlink = self.class.new(File.readlink(@path))

  def mountpoint?
    here = lstat
    above = parent.lstat
    here.dev != above.dev || here.ino == above.ino
  rescue Errno::ENOENT
    false
  end

  def read(length = nil, offset = 0, **options)
    return File.read(@path, length, offset) if length

    options.empty? ? File.read(@path) : File.read(@path, **options)
  end

  def binread(length = nil, offset = 0) = length ? File.binread(@path, length, offset) : File.binread(@path)
  def readlines(**options) = options.empty? ? File.readlines(@path) : File.readlines(@path, chomp: options.fetch(:chomp))
  def write(data, **options) = options.empty? ? File.write(@path, data) : File.write(@path, data, **options)
  def binwrite(data) = File.binwrite(@path, data)
  def each_line(&block) = File.foreach(@path, &block)
  def open(mode = "r", permission = nil, &block)
    permission ? File.open(@path, mode, permission, &block) : File.open(@path, mode, &block)
  end

  def chmod(mode) = File.chmod(mode, @path)
  def chown(owner, group) = File.chown(owner, group, @path)
  def truncate(length) = File.truncate(@path, length)
  def utime(atime, mtime) = File.utime(atime, mtime, @path)
  def rename(to) = File.rename(@path, to.to_s)
  def make_link(old) = File.link(old.to_s, @path)
  def make_symlink(old) = File.symlink(old.to_s, @path)
  def delete = File.directory?(@path) && !File.symlink?(@path) ? Dir.unlink(@path) : File.unlink(@path)
  def unlink = delete

  # The directory

  def mkdir(mode = nil) = mode ? Dir.mkdir(@path, mode) : Dir.mkdir(@path)
  def rmdir = Dir.rmdir(@path)
  def opendir(&block) = Dir.open(@path, &block)
  def entries = Dir.entries(@path).map { |name| self.class.new(name) }
  def each_entry(&block) = entries.each(&block) && nil

  def mkpath(mode: nil)
    return self if @path == "/" || File.directory?(@path)

    missing = []
    descend { |path| missing << path.to_s unless File.directory?(path.to_s) }
    missing.each do |path|
      mode ? Dir.mkdir(path, mode) : Dir.mkdir(path)
    rescue SystemCallError
      raise unless File.directory?(path)
    end
    self
  end

  def children(with_directory = true)
    with_directory = false if @path == "."
    names = Dir.entries(@path).reject { |name| name == "." || name == ".." }
    names.map { |name| self.class.new(with_directory ? File.join(@path, name) : name) }
  end

  def each_child(with_directory = true, &block) = children(with_directory).each(&block)

  def glob(pattern, flags = 0)
    found = Dir.glob(pattern, base: @path).map { |path| self + path }
    return found unless block_given?

    found.each { |path| yield path }
    nil
  end

  private

  def same_paths?(one, other) = one == other

  # ["a/b/", "c"] of "a/b/c", nil for a path that is only separators
  def chop_basename(path)
    base = File.basename(path)
    return nil if base.empty? || base == "/"

    [path[0, path.rindex(base)], base]
  end

  # ["/", ["a", "b"]] of "/a/b"
  def split_names(path)
    names = []
    while (parts = chop_basename(path))
      path, name = parts
      names.unshift(name)
    end
    [path, names]
  end

  def prepend_prefix(prefix, path)
    return File.dirname(prefix) if path.empty?
    return add_trailing_separator(File.dirname(prefix)) + path if prefix.include?("/")

    prefix + path
  end

  def add_trailing_separator(path) = path.end_with?("/") ? path : "#{path}/"

  def has_trailing_separator?(path)
    parts = chop_basename(path)
    !parts.nil? && parts[0].length + parts[1].length < path.length
  end

  def del_trailing_separator(path)
    return path if path.empty?

    stripped = path.sub(/\/+\z/, "")
    stripped.empty? ? "/" : stripped
  end

  def cleanpath_aggressive
    names = []
    path = @path
    while (parts = chop_basename(path))
      path, base = parts
      if base == ".." then names.unshift(base)
      elsif base != "." then names[0] == ".." ? names.shift : names.unshift(base)
      end
    end
    names.shift while names[0] == ".." && path.include?("/")
    self.class.new(prepend_prefix(path, File.join(*names)))
  end

  def cleanpath_conservative
    names = []
    path = @path
    while (parts = chop_basename(path))
      path, base = parts
      names.unshift(base) if base != "."
    end
    names.shift while names[0] == ".." && path.include?("/")
    return self.class.new(File.dirname(path)) if names.empty?

    joined = File.join(*names)
    if names.last != ".." && File.basename(@path) == "." then joined = File.join(joined, ".")
    elsif names.last != ".." && has_trailing_separator?(@path) then joined = add_trailing_separator(joined)
    end
    self.class.new(prepend_prefix(path, joined))
  end

  def plus(path, other)
    prefix2 = other
    indexes = []
    names = []
    while (parts = chop_basename(prefix2))
      prefix2, base = parts
      indexes.unshift(prefix2.length)
      names.unshift(base)
    end
    return other unless prefix2.empty?

    prefix1 = path
    loop do
      while !names.empty? && names.first == "."
        indexes.shift
        names.shift
      end
      break unless (parts = chop_basename(prefix1))

      prefix1, base = parts
      next if base == "."

      if base == ".." || names.empty? || names.first != ".."
        prefix1 += base
        break
      end
      indexes.shift
      names.shift
    end
    parts = chop_basename(prefix1)
    if !parts && File.basename(prefix1).include?("/")
      while !names.empty? && names.first == ".."
        indexes.shift
        names.shift
      end
    end
    return prefix1.empty? ? "." : prefix1 if names.empty?

    suffix = other[indexes.first..]
    parts || prefix1.empty? || prefix1.include?("/") ? (prefix1.empty? ? suffix : File.join(prefix1, suffix)) : prefix1 + suffix
  end
end

module Kernel
  def Pathname(path) = path.is_a?(Pathname) ? path : Pathname.new(path)
  private :Pathname
end
