# nfld's zstd (RFC 8878), for debug sections compressed with it (-gz=zstd; docs/notes/nfld.md). mrbbc's runtime has no library for
# it. Zstd.new(data, from, to).run is the text of the frames in data[from...to], or nil when they are damaged. No dictionaries; the
# content checksum is not checked (the caller knows the size).
module Nfld
  class Zstd
    MAGIC = 0xfd2fb528

    # A literals length or match length code: what it is at least, and how many bits follow
    LL_BASE = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048,
               4096, 8192, 16384, 32768, 65536].freeze
    LL_BITS = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16].freeze
    ML_BASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34,
               35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539].freeze
    ML_BITS = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5,
               7, 8, 9, 10, 11, 12, 13, 14, 15, 16].freeze
    # The distributions of the "predefined" mode, and their accuracy
    LL_DEFAULT = [4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1].freeze
    OF_DEFAULT = [1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1].freeze
    ML_DEFAULT = [1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                  1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1].freeze

    class Damaged < StandardError; end

    # A table of finite state entropy: by state, the symbol, the bits to read and what they are added to
    class Table
      attr_reader :log, :symbol, :bits, :base

      def initialize(log, symbol, bits, base)
        @log = log
        @symbol = symbol
        @bits = bits
        @base = base
      end
    end

    # The bits of data[from...to] from its end to its start; the highest set bit of the last byte only marks where they are.
    # left goes below 0 when more is read than there is, and those bits are 0.
    class Backward
      attr_reader :left

      def initialize(data, from, to)
        @data = data
        @from = from
        last = to > from ? data.getbyte(to - 1) : 0
        raise Damaged if last.nil? || last == 0
        high = 0
        high += 1 while last >> (high + 1) != 0
        @left = (to - from - 1) * 8 + high
        @at = to - 2 # the next byte to take
        @acc = last  # its low @have bits are the next ones, the highest first
        @have = high
      end

      def read(n)
        fill(n) if @have < n
        @left -= n
        @have -= n
        (@acc >> @have) & ((1 << n) - 1)
      end

      # The next n bits, not taken
      def peek(n)
        fill(n) if @have < n
        (@acc >> (@have - n)) & ((1 << n) - 1)
      end

      def skip(n)
        @left -= n
        @have -= n
      end

      def fill(n)
        acc = @acc & ((1 << @have) - 1)
        have = @have
        at = @at
        while have < n
          acc = (acc << 8) | (at >= @from ? @data.getbyte(at) : 0)
          at -= 1
          have += 8
        end
        @acc = acc
        @have = have
        @at = at
      end
    end

    def initialize(data, from, to)
      @data = data
      @at = from
      @end = to
    end

    def run
      out = "".b
      while @at < @end
        magic = little(4)
        if magic & 0xfffffff0 == 0x184d2a50 # (a frame to skip)
          size = little(4)
          @at += size
          next
        end
        return nil unless magic == MAGIC
        frame(out)
      end
      out
    rescue Damaged
      nil
    end

    def byte
      raise Damaged if @at >= @end
      b = @data.getbyte(@at)
      @at += 1
      b
    end

    def little(n)
      v = 0
      i = 0
      while i < n
        v |= byte << (8 * i)
        i += 1
      end
      v
    end

    def frame(out)
      descriptor = byte
      raise Damaged if descriptor & 0x08 != 0
      single = descriptor & 0x20 != 0
      byte unless single # (the window: the whole frame is kept)
      id = descriptor & 3
      raise Damaged if id != 0 && little(id == 3 ? 4 : id) != 0 # (no dictionaries)
      sizes = descriptor >> 6
      little(sizes == 0 ? (single ? 1 : 0) : 1 << sizes)
      @repeat = [1, 4, 8]
      @huffman = nil
      @tables = [nil, nil, nil] # literals lengths, offsets, match lengths: the last ones, for the "repeat" mode
      start = out.bytesize
      last = false
      until last
        head = little(3)
        last = head & 1 != 0
        size = head >> 3
        case (head >> 1) & 3
        when 0
          raise Damaged if @at + size > @end
          out << @data.byteslice(@at, size)
          @at += size
        when 1 then out << byte.chr * size
        when 2
          raise Damaged if size == 0 || @at + size > @end
          block(out, start, @at + size)
        else raise Damaged
        end
      end
      little(4) if descriptor & 0x04 != 0
    end

    # A compressed block, up to stop: literals, then sequences that say how many of them come before which earlier text
    def block(out, start, stop)
      literals = read_literals(stop)
      count = byte
      if count >= 128
        count = count < 255 ? ((count - 128) << 8) + byte : little(2) + 0x7f00
      end
      if count == 0
        raise Damaged unless @at == stop
        out << literals
        return
      end
      modes = byte
      raise Damaged if modes & 3 != 0
      lengths = table_of(0, modes >> 6, LL_DEFAULT, 6, 9, 35, stop)
      offsets = table_of(1, (modes >> 4) & 3, OF_DEFAULT, 5, 8, 31, stop)
      matches = table_of(2, (modes >> 2) & 3, ML_DEFAULT, 6, 9, 52, stop)
      sequences(out, start, literals, count, lengths, offsets, matches, stop)
      @at = stop
    end

    def sequences(out, start, literals, count, lengths, offsets, matches, stop)
      bits = Backward.new(@data, @at, stop)
      ll = bits.read(lengths.log)
      of = bits.read(offsets.log)
      ml = bits.read(matches.log)
      used = 0
      r1, r2, r3 = @repeat
      i = 0
      while i < count
        of_code = offsets.symbol[of]
        ml_code = matches.symbol[ml]
        ll_code = lengths.symbol[ll]
        value = (1 << of_code) + bits.read(of_code)
        length = ML_BASE[ml_code] + bits.read(ML_BITS[ml_code])
        literal = LL_BASE[ll_code] + bits.read(LL_BITS[ll_code])
        if value > 3
          offset = value - 3
          r3 = r2
          r2 = r1
          r1 = offset
        else
          # One of the last three; with no literals the numbers shift, and the fourth is the first less one.
          which = value - 1
          which += 1 if literal == 0
          if which == 0
            offset = r1
          else
            offset = which == 1 ? r2 : which == 2 ? r3 : r1 - 1
            r3 = r2 if which != 1
            r2 = r1
            r1 = offset
          end
        end
        raise Damaged if used + literal > literals.bytesize
        out << literals.byteslice(used, literal) if literal > 0
        used += literal
        raise Damaged if offset <= 0 || offset > out.bytesize - start
        copy(out, offset, length)
        i += 1
        next if i == count
        ll = lengths.base[ll] + bits.read(lengths.bits[ll])
        ml = matches.base[ml] + bits.read(matches.bits[ml])
        of = offsets.base[of] + bits.read(offsets.bits[of])
      end
      raise Damaged unless bits.left == 0
      @repeat = [r1, r2, r3]
      out << literals.byteslice(used, literals.bytesize - used) if used < literals.bytesize
    end

    # length bytes from offset back, which may run into what they make. Taken in slices below 128 bytes: a longer one is a view in
    # mrbbc's runtime (STR_VIEW_MIN), and the next append would copy the whole text.
    def copy(out, offset, length)
      from = out.bytesize - offset
      while length > 0
        n = length < 127 ? length : 127
        n = offset if offset < n
        out << out.byteslice(from, n)
        from += n
        length -= n
      end
    end

    def read_literals(stop)
      head = byte
      type = head & 3
      format = (head >> 2) & 3
      if type < 2 # plain, or one byte over and over
        size = if format & 1 == 0 then head >> 3
               elsif format == 1 then (head >> 4) + (byte << 4)
               else (head >> 4) + (little(2) << 4)
               end
        if type == 1
          return byte.chr * size
        end
        raise Damaged if @at + size > stop
        text = @data.byteslice(@at, size)
        @at += size
        return text
      end
      width = format < 2 ? 10 : format == 2 ? 14 : 18
      v = head | little(format < 2 ? 2 : format == 2 ? 3 : 4) << 8
      size = (v >> 4) & ((1 << width) - 1)
      packed = (v >> (4 + width)) & ((1 << width) - 1)
      finish = @at + packed
      raise Damaged if finish > stop
      @huffman = huffman_table(finish) if type == 2
      raise Damaged if @huffman.nil?
      out = "".b
      if format == 0
        huffman_stream(out, @at, finish, size)
      else
        first = little(2)
        second = little(2)
        third = little(2)
        quarter = (size + 3) / 4
        a = @at
        b = a + first
        c = b + second
        d = c + third
        raise Damaged if d > finish || quarter * 3 > size
        huffman_stream(out, a, b, quarter)
        huffman_stream(out, b, c, quarter)
        huffman_stream(out, c, d, quarter)
        huffman_stream(out, d, finish, size - quarter * 3)
      end
      @at = finish
      out
    end

    def huffman_stream(out, from, to, size)
      max, symbols, widths = @huffman
      bits = Backward.new(@data, from, to)
      i = 0
      while i < size
        at = bits.peek(max)
        out << symbols[at]
        bits.skip(widths[at])
        i += 1
      end
      raise Damaged unless bits.left == 0
    end

    # The tree's description: each symbol's weight (the last one's is what completes the tree). [the longest code, then by the next
    # that many bits: the symbol, its width]
    def huffman_table(stop)
      head = byte
      weights = []
      if head >= 128
        count = head - 127
        i = 0
        while i < count
          b = byte
          weights << (b >> 4)
          weights << (b & 15) if i + 1 < count
          i += 2
        end
      else
        finish = @at + head
        raise Damaged if finish > stop
        table = read_table(255, 6, finish)
        bits = Backward.new(@data, @at, finish)
        one = bits.read(table.log)
        two = bits.read(table.log)
        loop do
          weights << table.symbol[one]
          one = table.base[one] + bits.read(table.bits[one])
          if bits.left < 0
            weights << table.symbol[two]
            break
          end
          weights << table.symbol[two]
          two = table.base[two] + bits.read(table.bits[two])
          if bits.left < 0
            weights << table.symbol[one]
            break
          end
          raise Damaged if weights.size > 255
        end
        @at = finish
      end
      sum = 0
      weights.each do |w|
        raise Damaged if w > 11
        sum += 1 << (w - 1) if w > 0
      end
      raise Damaged if sum == 0
      max = 0
      max += 1 while sum >> max != 0
      rest = (1 << max) - sum
      raise Damaged if max > 11 || rest & (rest - 1) != 0
      last = 1
      last += 1 while rest >> last != 0
      weights << last
      symbols = Array.new(1 << max)
      widths = Array.new(1 << max)
      at = 0
      w = 1
      while w <= max
        s = 0
        while s < weights.size
          if weights[s] == w
            stop_at = at + (1 << (w - 1))
            while at < stop_at
              symbols[at] = s
              widths[at] = max + 1 - w
              at += 1
            end
          end
          s += 1
        end
        w += 1
      end
      [max, symbols, widths]
    end

    def table_of(which, mode, usual, usual_log, max_log, max_symbol, stop)
      table = case mode
              when 0 then build(usual, usual_log)
              when 1
                symbol = byte
                raise Damaged if symbol > max_symbol
                Table.new(0, [symbol], [0], [0])
              when 2 then read_table(max_symbol, max_log, stop)
              else @tables[which]
              end
      raise Damaged if table.nil?
      @tables[which] = table
    end

    # A distribution as it is written, bits from the low end up
    def read_table(max_symbol, max_log, stop)
      pos = @at * 8
      log = (forward(pos, 4, stop)) + 5
      pos += 4
      raise Damaged if log > max_log
      remaining = (1 << log) + 1
      threshold = 1 << log
      width = log + 1
      counts = []
      while remaining > 1 && counts.size <= max_symbol
        most = 2 * threshold - 1 - remaining
        v = forward(pos, width, stop)
        if (v & (threshold - 1)) < most
          count = v & (threshold - 1)
          pos += width - 1
        else
          count = v & (2 * threshold - 1)
          count -= most if count >= threshold
          pos += width
        end
        count -= 1 # (-1 is a symbol of less than one part)
        remaining -= count < 0 ? -count : count
        counts << count
        if count == 0
          loop do
            more = forward(pos, 2, stop)
            pos += 2
            more.times { counts << 0 }
            break if more != 3
          end
        end
        while remaining < threshold
          width -= 1
          threshold >>= 1
        end
      end
      raise Damaged if remaining != 1 || counts.size > max_symbol + 1
      @at = (pos + 7) >> 3
      raise Damaged if @at > stop
      build(counts, log)
    end

    # n bits from bit pos, those past stop 0
    def forward(pos, n, stop)
      i = pos >> 3
      v = 0
      shift = 0
      while shift < (pos & 7) + n
        v |= @data.getbyte(i) << shift if i < stop
        shift += 8
        i += 1
      end
      (v >> (pos & 7)) & ((1 << n) - 1)
    end

    def build(counts, log)
      size = 1 << log
      symbol = Array.new(size, 0)
      upto = Array.new(counts.size, 0) # the next state number of each symbol
      high = size - 1
      counts.each_with_index do |count, s|
        next unless count == -1
        symbol[high] = s
        high -= 1
        upto[s] = 1
      end
      step = (size >> 1) + (size >> 3) + 3
      mask = size - 1
      pos = 0
      counts.each_with_index do |count, s|
        next if count <= 0
        upto[s] = count
        count.times do
          symbol[pos] = s
          pos = (pos + step) & mask
          pos = (pos + step) & mask while pos > high
        end
      end
      raise Damaged unless pos == 0
      bits = Array.new(size, 0)
      base = Array.new(size, 0)
      u = 0
      while u < size
        s = symbol[u]
        x = upto[s]
        upto[s] = x + 1
        n = log
        n -= 1 while x >> (log - n + 1) != 0
        bits[u] = n
        base[u] = (x << n) - size
        u += 1
      end
      Table.new(log, symbol, bits, base)
    end
  end
end
