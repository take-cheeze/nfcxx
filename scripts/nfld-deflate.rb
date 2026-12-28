# --compress-debug-sections=zlib (docs/notes/nfld.md, "Compressed debug sections"): mrbbc's runtime has no Zlib, so this is a
# DEFLATE compressor (RFC 1951) in Ruby: one place tried for a match, as zlib's fastest level, and Huffman codes of the block's own.
# The system's zlib and zstd: the compiled linker's calls are C (nfld-codec.c, nfld-codec.natives), CRuby's are Ruby.
module NfldCodec; end
require_relative "nfld-codec-ruby" if defined?(RubyVM)

module Nfld
  class Deflate
    SHARD = 1 << 20 # bytes compressed on their own, so that processes can share them
    TOKENS = 1 << 15 # literals and matches of a block
    MOD = 65521 # (Adler-32)

    LEN_BASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258].freeze
    LEN_BITS = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0].freeze
    DIST_BASE = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                 8193, 12289, 16385, 24577].freeze
    DIST_BITS = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13].freeze
    ORDER = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15].freeze # (of the code lengths' code lengths)

    # The code of a match's length, and of its distance less one (above 256, by its 128s)
    def self.len_codes
      table = Array.new(259, 0)
      LEN_BASE.each_with_index { |base, c| (base...[base + (1 << LEN_BITS[c]), 259].min).each { |n| table[n] = c } }
      table[258] = 28
      table
    end

    def self.dist_codes
      table = Array.new(512, 0)
      DIST_BASE.each_with_index do |base, c|
        d = base - 1
        last = d + (1 << DIST_BITS[c])
        while d < last
          table[d < 256 ? d : 256 + (d >> 7)] = c
          d += d < 256 ? 1 : 128
        end
      end
      table
    end

    LEN_CODE = len_codes.freeze
    DIST_CODE = dist_codes.freeze

    # A copy of data[from...to] in a String that mrbbc knows to be one, so that reading its bytes is not a send to whatever
    # `data` may be
    def self.run_of(data, from, to)
      run = ""
      run << data.byteslice(from, to - from)
    end

    def self.adler32(source, from, to)
      data = run_of(source, from, to)
      to -= from
      a = 1
      b = 0
      i = 0
      while i < to
        stop = i + 3800 < to ? i + 3800 : to
        most = stop - 7
        while i < most # (eight bytes a step)
          c0 = data.getbyte(i)
          c1 = data.getbyte(i + 1)
          c2 = data.getbyte(i + 2)
          c3 = data.getbyte(i + 3)
          c4 = data.getbyte(i + 4)
          c5 = data.getbyte(i + 5)
          c6 = data.getbyte(i + 6)
          c7 = data.getbyte(i + 7)
          b += (a << 3) + (c0 << 3) + c1 * 7 + c2 * 6 + c3 * 5 + (c4 << 2) + c5 * 3 + (c6 << 1) + c7
          a += c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7
          i += 8
        end
        while i < stop
          a += data.getbyte(i)
          b += a
          i += 1
        end
        a %= MOD
        b %= MOD
      end
      b << 16 | a
    end

    # The checksum of two runs from theirs, the second `length` long
    def self.adler32_join(first, second, length)
      a1 = first & 0xffff
      a = (a1 + (second & 0xffff) + MOD - 1) % MOD
      b = ((first >> 16) + (second >> 16) + length % MOD * (a1 + MOD - 1)) % MOD
      b << 16 | a
    end

    def initialize
      @head = Array.new(1 << 15, -1)
      @tok = Array.new(TOKENS, 0)
      @lit = Array.new(286, 0)
      @dist = Array.new(30, 0)
    end

    # data[from...to] as DEFLATE blocks that end at a byte, none of them the last: shards are put one behind another
    def shard(source, from, to)
      data = Deflate.run_of(source, from, to)
      to -= from
      from = 0
      @out = "\0".b * (to - from + (to - from >> 3) + 1024)
      @at = 0
      @acc = 0
      @n = 0
      head = @head
      head.fill(-1)
      tok = @tok
      lit = @lit
      dist = @dist
      lit.fill(0)
      dist.fill(0)
      count = 0
      i = from
      stop = to - 4
      word = 0
      after = -1 # (where word can be had from the word before)
      while i < to
        length = 0
        if i <= stop
          if i == after
            word = word >> 8 | data.getbyte(i + 3) << 24
          else
            word = data.getbyte(i) | data.getbyte(i + 1) << 8 | data.getbyte(i + 2) << 16 | data.getbyte(i + 3) << 24
          end
          after = i + 1
          b0 = word & 255
          h = (word * 506832829 >> 17) & 0x7fff # (the product stays a small Integer: below 2^62)
          j = head[h]
          head[h] = i
          if j >= 0 && i - j <= 32768 && data.getbyte(j) == b0 && data.getbyte(j + 1) == word >> 8 & 255 &&
             data.getbyte(j + 2) == word >> 16 & 255 && data.getbyte(j + 3) == word >> 24
            most = to - i < 258 ? to - i : 258
            length = 4
            length += 1 while length < most && data.getbyte(j + length) == data.getbyte(i + length)
          end
        end
        if length == 0
          c = data.getbyte(i)
          tok[count] = c
          lit[c] += 1
          i += 1
        else
          d = i - j
          tok[count] = length << 16 | d
          lit[257 + LEN_CODE[length]] += 1
          dist[DIST_CODE[d <= 256 ? d - 1 : 256 + (d - 1 >> 7)]] += 1
          i += length
        end
        count += 1
        if count == TOKENS
          block(count)
          count = 0
          lit.fill(0)
          dist.fill(0)
        end
      end
      block(count) if count > 0
      bits(0, 3) # an empty stored block: it ends at a byte (a sync flush)
      align
      bits(0xffff0000, 32)
      align
      @out.byteslice(0, @at)
    end

    private

    # `n` bits of v, lowest first
    def bits(v, n)
      @acc |= v << @n
      @n += n
      while @n >= 8
        @out.setbyte(@at, @acc & 255)
        @at += 1
        @acc >>= 8
        @n -= 8
      end
    end

    def align
      bits(0, 8 - @n) if @n > 0
    end

    # The lengths of a Huffman code for these counts, none longer than `limit`
    def lengths(counts, limit)
      freq = counts.dup
      loop do
        used = []
        freq.each_with_index { |f, s| used << (f << 9 | s) if f > 0 }
        out = Array.new(freq.size, 0)
        if used.size < 2 # (a code has two words at least)
          s = used.empty? ? 0 : used[0] & 511
          out[s] = 1
          out[s == 0 ? 1 : 0] = 1
          return out
        end
        used.sort!
        n = used.size
        weight = Array.new(2 * n, 0)
        parent = Array.new(2 * n, 0)
        n.times { |k| weight[k] = used[k] >> 9 }
        leaf = 0
        node = n
        made = n
        while made < 2 * n - 1 # the two lightest of the leaves and of the nodes, each in order
          w = 0
          2.times do
            if leaf < n && (node >= made || weight[leaf] <= weight[node])
              pick = leaf
              leaf += 1
            else
              pick = node
              node += 1
            end
            parent[pick] = made
            w += weight[pick]
          end
          weight[made] = w
          made += 1
        end
        depth = Array.new(2 * n, 0)
        k = 2 * n - 3
        while k >= 0
          depth[k] = depth[parent[k]] + 1
          k -= 1
        end
        longest = 0
        n.times do |m|
          out[used[m] & 511] = depth[m]
          longest = depth[m] if depth[m] > longest
        end
        return out if longest <= limit
        freq = freq.map { |f| f == 0 ? 0 : f + 1 >> 1 }
      end
    end

    # The canonical code's words for these lengths, turned round as the stream wants them
    def codes(len)
      count = Array.new(16, 0)
      len.each { |l| count[l] += 1 }
      count[0] = 0
      following = Array.new(16, 0)
      code = 0
      (1..15).each do |l|
        code = code + count[l - 1] << 1
        following[l] = code
      end
      len.map do |l|
        next 0 if l == 0
        c = following[l]
        following[l] = c + 1
        r = 0
        l.times do
          r = r << 1 | c & 1
          c >>= 1
        end
        r
      end
    end

    def block(count)
      @lit[256] = 1
      ll = lengths(@lit, 15)
      dl = lengths(@dist, 15)
      all = ll + dl
      cf = Array.new(19, 0)
      all.each { |l| cf[l] += 1 }
      cl = lengths(cf, 7)
      cc = codes(cl)
      bits(4, 3) # not the last one, with codes of its own
      bits(286 - 257, 5)
      bits(30 - 1, 5)
      bits(19 - 4, 4)
      ORDER.each { |s| bits(cl[s], 3) }
      all.each { |l| bits(cc[l], cl[l]) }
      lc = codes(ll)
      dc = codes(dl)
      tok = @tok
      words = [] # the bits, 32 at a time: one pack writes them
      acc = @acc
      n = @n
      k = 0
      while k < count
        t = tok[k]
        k += 1
        if t < 256
          acc |= lc[t] << n
          n += ll[t]
        else
          length = t >> 16
          c = LEN_CODE[length]
          s = 257 + c
          acc |= lc[s] << n
          n += ll[s]
          acc |= (length - LEN_BASE[c]) << n
          n += LEN_BITS[c]
          if n >= 32
            words << (acc & 0xffffffff)
            acc >>= 32
            n -= 32
          end
          d = (t & 0xffff) - 1
          c = DIST_CODE[d < 256 ? d : 256 + (d >> 7)]
          acc |= dc[c] << n
          n += dl[c]
          acc |= (d + 1 - DIST_BASE[c]) << n
          n += DIST_BITS[c]
        end
        if n >= 32
          words << (acc & 0xffffffff)
          acc >>= 32
          n -= 32
        end
      end
      packed = words.pack("V*")
      @out[@at, packed.bytesize] = packed
      @at += packed.bytesize
      @acc = 0
      @n = 0
      bits(acc, n)
      bits(lc[256], ll[256])
    end
  end

  class Linker
    SHF_COMPRESSED_OUT = 0x800

    # The debug sections of the written output are made zlib ones, and what follows the loaded part is written again
    # false, with nothing changed, when a section that was compressed as it was made is not smaller that way
    def compress_debug
      back = @outs.select { |o| o.flags & SHF_ALLOC == 0 && o.type != SHT_NOBITS }
      return true if back.none? { |o| o.name.start_with?(".debug_") && o.size > 0 }
      zstd = @o.compress_debug == :zstd
      made = {} # a streamed section -> its contents
      (@streamed || {}).each do |o, slices|
        chunks = []
        slices.each { |slice| chunks.concat(slice.chunks) }
        made[o] = compressed(o, chunks)
        return false if made[o].bytesize >= o.size
      end
      file = File.binread(@o.out)
      shards = [] # [section, from, to] in the file
      back.each do |o|
        next unless o.name.start_with?(".debug_") && !made.key?(o)
        at = o.pos
        while at < o.pos + o.size
          to = at + Deflate::SHARD < o.pos + o.size ? at + Deflate::SHARD : o.pos + o.size
          shards << [o, at, to]
          at = to
        end
      end
      done = deflate_shards(file, shards)
      start = back.map(&:pos).min
      out = "".b
      out << file.byteslice(0, start)
      k = 0
      back.each do |o|
        packed = made[o]
        if packed.nil? && o.name.start_with?(".debug_") && o.size > 0
          chunks = []
          while k < shards.size && shards[k][0].equal?(o)
            chunks << [done[k][0], done[k][1], shards[k][2] - shards[k][1]]
            k += 1
          end
          packed = compressed(o, chunks)
          packed = nil if packed.bytesize >= o.size
        end
        if packed.nil?
          part = file.byteslice(o.pos, o.size)
        else
          part = packed
          o.flags |= SHF_COMPRESSED_OUT
          o.align = 8
        end
        at = Nfld.align(out.bytesize, o.align)
        out << "\0".b * (at - out.bytesize)
        o.pos = at
        o.size = part.bytesize
        out << part
      end
      @file_end = out.bytesize
      head = "\0".b * (64 + 56 * @phnum)
      tail = "".b
      write_headers(head, tail)
      out.bytesplice(0, head.bytesize, head)
      out << tail
      File.binwrite(@o.out, out)
      true
    end

    # A section's contents from its chunks, [checksum, compressed bytes, length]: Elf64_Chdr; then for zlib its two bytes, the
    # chunks, a last empty block and the checksum, for zstd the frames
    def compressed(o, chunks)
      zstd = @o.compress_debug == :zstd
      packed = "".b
      packed << [zstd ? 2 : 1, 0, o.size, o.align].pack("VVQ<Q<")
      packed << "\x78\x01".b unless zstd
      sum = 1
      chunks.each do |checksum, bytes, length|
        packed << bytes
        sum = Deflate.adler32_join(sum, checksum, length) unless zstd
      end
      packed << "\x03\0".b << [sum].pack("N") unless zstd
      packed
    end

    # [checksum, compressed bytes, length] of each Deflate::SHARD of a streamed slice's bytes, with the zeros around them
    def chunks_of(slice, bytes)
      run = bytes
      if slice.lead > 0 || slice.room != bytes.bytesize
        run = "".b
        run << "\0".b * slice.lead
        run << bytes
        run << "\0".b * (slice.room - run.bytesize)
      end
      z = (@compressor ||= compressor)
      chunks = []
      at = 0
      while at < run.bytesize
        to = at + Deflate::SHARD < run.bytesize ? at + Deflate::SHARD : run.bytesize
        sum, packed_bytes = packed(z, run, [nil, at, to])
        chunks << [sum, packed_bytes, to - at]
        at = to
      end
      chunks
    end

    # [checksum, bytes] of each shard, by as many processes as there are processors
    def deflate_shards(file, shards)
      done = Array.new(shards.size)
      jobs = [@o.jobs || Nfld.processors, shards.size].min
      others = []
      (1...jobs).each do |j|
        other = deflate_elsewhere(file, shards, j, jobs)
        break if other.nil?
        others << other
      end
      deflate_some(file, shards, 0, jobs) { |i, sum, bytes| done[i] = [sum, bytes] }
      others.each do |pid, pipe|
        text = pipe.read.b
        pipe.close
        Process.wait(pid)
        next unless $?.success?
        at = 0
        while at < text.bytesize
          i, sum, size = text.byteslice(at, 12).unpack("VVV")
          done[i] = [sum, text.byteslice(at + 12, size)]
          at += 12 + size
        end
      end
      missing = (0...shards.size).select { |i| done[i].nil? } # (a process that failed, or none to be had)
      z = compressor
      missing.each { |i| done[i] = packed(z, file, shards[i]) }
      done
    end

    def compressor = @o.compress_debug == :zstd ? ZstdOut.new : Deflate.new

    # [checksum, bytes] of a shard, by the system's library as mold does, at its levels; by z, this linker's own compressor,
    # when there is none. A zstd frame has no checksum here.
    def packed(z, file, shard)
      from = shard[1]
      to = shard[2]
      zstd = @o.compress_debug == :zstd
      bytes = zstd ? NfldCodec.z_zstd(file, from, to, 3) : NfldCodec.z_deflate(file, from, to, 1)
      sum = zstd ? 0 : NfldCodec.z_adler32(file, from, to) || Deflate.adler32(file, from, to)
      [sum, bytes.nil? ? z.shard(file, from, to) : bytes.b]
    end

    def deflate_some(file, shards, first, step)
      z = compressor
      i = first
      while i < shards.size
        sum, bytes = packed(z, file, shards[i])
        yield i, sum, bytes
        i += step
      end
    end

    def deflate_elsewhere(file, shards, first, step)
      pipe, answer = IO.pipe
      pid = fork do
        done = false
        begin
          text = "".b
          deflate_some(file, shards, first, step) { |i, sum, bytes| text << [i, sum, bytes.bytesize].pack("VVV") << bytes }
          answer.write(text)
          done = true
        rescue Error, SystemCallError
          done = false
        end
        exit!(done ? 0 : 1)
      end
      answer.close
      [pid, pipe]
    rescue SystemCallError, NotImplementedError
      nil
    end
  end
end
