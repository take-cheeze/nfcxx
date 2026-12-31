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

  # CRuby's zlib can raise BufError from a deflate that a signal interrupted (a worker process's exit, say); a new stream on
  # the same bytes writes the same output, so the call is made again. The stream that failed is unfinished, and zlib
  # before 1.3 (ubuntu-22.04's) says so when it is closed (DataError): that error took the place of the retry, and a link
  # with -gz failed about once in many runs there. Its close's error is dropped; the collector frees what is left.
  def self.z_deflate(data, from, to, level)
    return nil unless library?("zlib")
    tries = 0
    begin
      z = Zlib::Deflate.new(level, -15)
      out = z.deflate(data.byteslice(from, to - from), Zlib::SYNC_FLUSH)
      z.finish # (the last block is dropped; zlib before 1.3 says an unfinished stream is damaged when it is closed)
      z.close
      out
    rescue Zlib::BufError
      begin
        z.close
      rescue Zlib::Error
        nil
      end
      retry if (tries += 1) < 100
      raise
    end
  end

  def self.z_adler32(data, from, to)
    library?("zlib") ? Zlib.adler32(data.byteslice(from, to - from)) : nil
  end

  # The build ID's checksums of data[from...to]: zlib's CRC-32 and Adler-32, as eight bytes. Without CRuby's zlib they are
  # nfld's own in Ruby, which are the same numbers much later. `before` is "" or the eight bytes of what these bytes follow:
  # the sums are then of both.
  def self.sums(data, from, to, before)
    crc, adler = before.empty? ? [0, 1] : before.unpack("VV")
    if library?("zlib")
      piece = from == 0 && to == data.bytesize ? data : data.byteslice(from, to - from)
      return [Zlib.crc32(piece, crc), Zlib.adler32(piece, adler)].pack("VV")
    end
    @crc_tables ||= Nfld.crc_tables
    more = [Nfld.crc_of(@crc_tables, data, from, to - from), Nfld::Deflate.adler32(data, from, to)]
    return more.pack("VV") if before.empty?
    [Nfld.crc_join(crc, more[0], to - from), Nfld::Deflate.adler32_join(adler, more[1], to - from)].pack("VV")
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

  # The compiled linker's table of a merged section's strings (nfld-codec.c): CRuby's linker has the Hash of Linker#merge.
  def self.strs_new(_align, _unit, _constants, _own) = nil

  # (CRuby's linker looks at each symbol of a file for those in a merged section, Linker#move_symbols)
  def self.syms_in(_data, _first, _count, _marks) = nil

  # (CRuby's linker lists a shared library's names in a Hash, SharedFile#list: no look in the library's own table)
  def self.dso_split(_data, _hash, _syms, _count) = nil
  def self.dso_find(_files, _places, from, _name) = -2 - from

  # (CRuby's linker looks a symbol's name up in its Hashes: no table of names)
  def self.names_new = nil

  # (nor an input that is one)
  def self.read_ahead(_data) = nil

  # CRuby has no String that is a mapped file: the output is written slice by slice (Linker#write_slice).
  def self.out_map(_path, _size) = nil

  def self.out_cut(path, size)
    File.truncate(path, size) if File.size(path) > size
    size
  end

  def self.out_copy(dst, at, src, from, len)
    dst.bytesplice(at, len, src, from, len)
    len
  end

  # (CRuby's Linker#relocate_words reads an Array of a piece's words and never asks: none is applied here)
  def self.relocs(_out, _base, _data, at, *_rest) = at

  # Where the byte at `at` of a section went (ObjectFile#riscv_place): `places` are where bytes were taken out, in order, and
  # `gone` how many had gone in all after each
  def self.riscv_place(places, gone, at)
    low = 0
    high = places.size
    while low < high # (the first cut at or behind it)
      mid = (low + high) / 2
      if places[mid] < at then low = mid + 1
      else high = mid
      end
    end
    return at if low == 0
    before = low == 1 ? 0 : gone[low - 2]
    went = gone[low - 1] - before
    inside = at - places[low - 1]
    at - before - (inside < went ? inside : went)
  end

  # (nor does its riscv_relocate)
  def self.riscv_relocs(_out, _base, _data, at, *_rest) = at

  # (and so no words of that table's to look a place up in: what nfld-codec.c does with them, for the record)
  def self.strs_place(places, news, at)
    count = places.unpack1("V")
    i = places.unpack1("V", offset: 8 + 8 * count + 4 * (at >> 5)) if 8 + 8 * count + 4 * (at >> 5) + 4 <= places.bytesize
    i ||= count - 1
    i += 1 while i + 1 < count && places.unpack1("V", offset: 16 + 8 * i) <= at
    from, to = places.unpack("VV", offset: 8 + 8 * i)
    to = news.unpack1("V", offset: 12 + 8 * (to - 0x80000000)) if to >= 0x80000000
    to + at - from
  end
end
