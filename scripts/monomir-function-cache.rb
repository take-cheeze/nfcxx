# Reuse Path B function text only after whole-module MIR rewrites. Never
# deserialize objects from disk. The cache contains checksummed IR text.
require "fileutils"
require "tempfile"

class MonomirFunctionCache
  def self.open(input, context)
    stamp = File.read(File.join(File.dirname(input), "mir-context"))
    version = Digest::SHA256.hexdigest(Marshal.dump([stamp, context,
      ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]]))
    new(File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "lowered", version))
  rescue SystemCallError
    nil
  end

  def initialize(dir)
    @dir = dir
    FileUtils.mkdir_p(dir)
    @hits = @misses = 0
  end

  # Lowering can introduce array layouts and literal data. Only cache a
  # function if it adds neither, and require the same declarations on entry.
  # Both tables grow monotonically during the loop.
  def lookup(fn)
    @path = nil
    @misses += 1
    # Function-valued arguments can consult the raw dump for a signature.
    return if $unknown_intrinsics || fn[:body].include?("fn ")

    counts = [$array_types.size, $literal_names.size]
    if counts != @counts
      @counts = counts
      @prefix = Digest::SHA256.digest(Marshal.dump([$array_types.keys, $literal_names.values]))
    end
    key = Digest::SHA256.hexdigest(@prefix + Marshal.dump(fn))
    @path = File.join(@dir, key)
    return unless File.file?(@path)

    entry = File.read(@path)
    return unless entry.valid_encoding?

    checksum, text = entry.split("\n", 2)
    return unless text && checksum == fingerprint(text)

    @hits += 1
    @misses -= 1
    text
  rescue SystemCallError
    nil
  end

  def store(text)
    return unless @path && !$unknown_intrinsics && @counts == [$array_types.size, $literal_names.size]

    Tempfile.create(".lowered", @dir) do |file|
      file.puts fingerprint(text)
      file.write(text)
      file.close
      File.rename(file.path, @path)
    end
  rescue SystemCallError
    nil
  end

  def report
    log = ENV["NFCXX_CACHE_LOG"]
    return if log.to_s.empty?

    File.open(log, "a") { |f| f.puts "mrustc-lowered hits=#{@hits} misses=#{@misses}" }
  rescue SystemCallError
    nil
  end

  private

  def fingerprint(text)
    (Digest::SHA256.new << File.basename(@path) << text).hexdigest
  end
end
