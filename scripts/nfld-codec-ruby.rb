# NfldCodec under CRuby: what scripts/nfld-codec.c does for the compiled linker (docs/notes/nfld.md). zlib through CRuby's
# own library, zstd through Fiddle. Each call gives nil when its library is not there.
module NfldCodec
  def self.library?(name)
    return false if ENV["NFLD_BUILTIN_CODEC"]
    require name
    true
  rescue LoadError
    false
  end

  # Zlib::Deflate#deflate has raised BufError now and then on an AArch64 CI runner (not reproduced). A fresh stream gives the
  # same bytes; nil after three, and the caller's own compressor takes the shard.
  def self.z_deflate(data, from, to, level)
    return nil unless library?("zlib")
    part = data.byteslice(from, to - from)
    3.times do
      z = Zlib::Deflate.new(level, -15)
      begin
        return z.deflate(part, Zlib::SYNC_FLUSH)
      rescue Zlib::BufError
        next
      ensure
        begin
          # the last block is dropped; zlib before 1.3 says an unfinished stream is damaged when it is closed
          z.finish
          z.close
        rescue Zlib::Error # a stream that raised need not finish
        end
      end
    end
    nil
  end

  def self.z_adler32(data, from, to)
    library?("zlib") ? Zlib.adler32(data.byteslice(from, to - from)) : nil
  end

  # [compressBound, compress, isError] of libzstd, or nil
  def self.zstd
    return @zstd if defined?(@zstd)
    @zstd = nil
    return nil unless library?("fiddle")
    lib = Fiddle.dlopen(RUBY_PLATFORM.include?("darwin") ? "libzstd.1.dylib" : "libzstd.so.1")
    size = Fiddle::TYPE_SIZE_T
    pointer = Fiddle::TYPE_VOIDP
    @zstd = [Fiddle::Function.new(lib["ZSTD_compressBound"], [size], size),
             Fiddle::Function.new(lib["ZSTD_compress"], [pointer, size, pointer, size, Fiddle::TYPE_INT], size),
             Fiddle::Function.new(lib["ZSTD_isError"], [size], Fiddle::TYPE_INT)]
  rescue Fiddle::DLError
    @zstd
  end

  def self.z_zstd(data, from, to, level)
    bound, compress, failed = zstd
    return nil if bound.nil?
    part = data.byteslice(from, to - from)
    out = "\0".b * bound.call(part.bytesize)
    size = compress.call(out, out.bytesize, part, part.bytesize, level)
    failed.call(size) == 0 ? out.byteslice(0, size) : nil
  end
end
