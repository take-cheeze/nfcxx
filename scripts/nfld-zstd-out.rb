# --compress-debug-sections=zstd (docs/notes/nfld.md, "Compressed debug sections"): a Zstandard compressor (RFC 8878) in Ruby,
# as mrbbc's runtime has none. Matches are found as for zlib (nfld-deflate.rb); literals and sequences have codes of the block's
# own. Each shard is a frame of its own, so that processes can share them.
module Nfld
  class ZstdOut < Deflate
    BLOCK = 1 << 17 # the most that a block can stand for

    # A literals length's and a match length's code (by the length, below 64 and 128), and what each code starts at
    def self.code_table(base, size, less)
      table = Array.new(size, 0)
      base.each_with_index do |from, code|
        to = base[code + 1] || (1 << 20)
        n = from - less
        while n < to - less && n < size
          table[n] = code if n >= 0
          n += 1
        end
      end
      table
    end

    LL_CODE = code_table(Zstd::LL_BASE, 64, 0).freeze
    ML_CODE = code_table(Zstd::ML_BASE, 128, 3).freeze # (by the length less 3)

    # The encoder of a finite state entropy code: its counts add up to 1 << log, -1 standing for "less than one"
    class Fse
      attr_reader :log, :states, :delta_bits, :delta_state

      def initialize(norm, log)
        @log = log
        size = 1 << log
        spread = Array.new(size, 0)
        high = size - 1
        norm.each_with_index do |count, s|
          next unless count == -1
          spread[high] = s
          high -= 1
        end
        at = 0
        step = (size >> 1) + (size >> 3) + 3
        norm.each_with_index do |count, s|
          count.times do
            spread[at] = s
            at = (at + step) & (size - 1)
            at = (at + step) & (size - 1) while at > high
          end
        end
        from = Array.new(norm.size, 0)
        total = 0
        @delta_bits = Array.new(norm.size, 0)
        @delta_state = Array.new(norm.size, 0)
        norm.each_with_index do |count, s|
          from[s] = total
          if count == -1 || count == 1
            @delta_bits[s] = (log << 16) - size
            @delta_state[s] = total - 1
            total += 1
          elsif count > 1
            most = log
            v = count - 1
            while v > 1
              v >>= 1
              most -= 1
            end
            @delta_bits[s] = (most << 16) - (count << most)
            @delta_state[s] = total - count
            total += count
          end
        end
        @states = Array.new(size, 0)
        spread.each_with_index do |s, u|
          @states[from[s]] = size + u
          from[s] += 1
        end
      end

      # The state that an encoder of this symbol, the last of the stream, starts from
      def first(s)
        n = (@delta_bits[s] + (1 << 15)) >> 16
        value = (n << 16) - @delta_bits[s]
        @states[(value >> n) + @delta_state[s]]
      end
    end

    # data[from...to] as a frame of its own
    def shard(source, from, to)
      data = Deflate.run_of(source, from, to)
      size = to - from
      out = "".b
      out << [Zstd::MAGIC, 0xa0, size].pack("VCV") # one segment, its size in four bytes
      head = @head
      head.fill(-1)
      lits = []
      seqs = [] # by sequence: literals before the match, its length, its distance
      block_at = 0
      run_at = 0
      @last = 1 # the offset of the frame's last match, which a decoder keeps
      i = 0
      stop = size - 4
      word = 0
      after = -1
      while i < size
        length = 0
        if i <= stop
          if i == after
            word = word >> 8 | data.getbyte(i + 3) << 24
          else
            word = data.getbyte(i) | data.getbyte(i + 1) << 8 | data.getbyte(i + 2) << 16 | data.getbyte(i + 3) << 24
          end
          after = i + 1
          h = (word * 506832829 >> 17) & 0x7fff
          j = head[h]
          head[h] = i
          if j >= 0 && i - j <= 32768 && data.getbyte(j) == word & 255 && data.getbyte(j + 1) == word >> 8 & 255 &&
             data.getbyte(j + 2) == word >> 16 & 255 && data.getbyte(j + 3) == word >> 24
            most = block_at + BLOCK - i
            most = size - i if size - i < most
            most = 1024 if most > 1024
            if most >= 4
              length = 4
              length += 1 while length < most && data.getbyte(j + length) == data.getbyte(i + length)
            end
          end
        end
        if length == 0
          lits << data.getbyte(i)
          i += 1
        else
          seqs << i - run_at << length << i - j
          i += length
          run_at = i
        end
        if i - block_at >= BLOCK || i >= size
          emit(out, data, block_at, i, lits, seqs)
          block_at = i
          run_at = i
          lits.clear
          seqs.clear
        end
      end
      emit(out, data, 0, 0, lits, seqs) if size == 0
      out
    end

    private

    # A block for data[from...to], the frame's last when it ends the data; as it is when that is shorter
    def emit(out, data, from, to, lits, seqs)
      last = to >= data.bytesize ? 1 : 0
      packed = literals(lits)
      before = @last
      packed << sequences(seqs)
      if packed.bytesize < to - from
        head = last | 2 << 1 | packed.bytesize << 3
        out << [head & 255, head >> 8 & 255, head >> 16].pack("CCC") << packed
      else
        @last = before # (the decoder sees none of this block's matches)
        head = last | (to - from) << 3
        out << [head & 255, head >> 8 & 255, head >> 16].pack("CCC") << data.byteslice(from, to - from)
      end
    end

    # The literals section: a Huffman code's when that is shorter than the bytes
    def literals(lits)
      n = lits.size
      head = 3 << 2 | n << 4 # (raw, the size in 20 bits)
      raw = [head & 255, head >> 8 & 255, head >> 16].pack("CCC")
      raw << lits.pack("C*")
      return raw if n < 64
      counts = Array.new(256, 0)
      i = 0
      while i < n
        counts[lits[i]] += 1
        i += 1
      end
      most = 255
      most -= 1 while counts[most] == 0
      used = 0
      counts.each { |c| used += 1 if c > 0 }
      return raw if used < 2
      len = lengths(counts, 11)
      longest = len.max
      weight = Array.new(most + 1) { |s| len[s] == 0 ? 0 : longest + 1 - len[s] }
      tree = weights(weight)
      return raw if tree.nil?
      # the codes, by weight and then by symbol
      code = Array.new(256, 0)
      at = 0
      w = 1
      while w <= longest
        weight.each_with_index do |of, s|
          next unless of == w
          code[s] = at >> (w - 1)
          at += 1 << (w - 1)
        end
        w += 1
      end
      quarter = (n + 3) / 4
      streams = [0, 1, 2, 3].map { |k| backwards(lits, k * quarter, k == 3 ? n : (k + 1) * quarter, code, len) }
      size = tree.bytesize + 6 + streams[0].bytesize + streams[1].bytesize + streams[2].bytesize + streams[3].bytesize
      return raw if size + 5 >= raw.bytesize || streams[0].bytesize > 0xffff || streams[1].bytesize > 0xffff || streams[2].bytesize > 0xffff
      head = 2 | 3 << 2 | n << 4 | size << 22
      text = [head & 0xffffffff, head >> 32].pack("VC")
      text << tree << [streams[0].bytesize, streams[1].bytesize, streams[2].bytesize].pack("vvv")
      streams.each { |s| text << s }
      text
    end

    # lits[from...to] in their codes, the last one first
    def backwards(lits, from, to, code, len)
      words = []
      acc = 0
      n = 0
      i = to - 1
      while i >= from
        s = lits[i]
        acc |= code[s] << n
        n += len[s]
        if n >= 32
          words << (acc & 0xffffffff)
          acc >>= 32
          n -= 32
        end
        i -= 1
      end
      closed(words, acc, n)
    end

    # The bits of a backward stream: the words, what is left, and the bit that marks its end
    def closed(words, acc, n)
      acc |= 1 << n
      n += 1
      text = words.pack("V*")
      while n > 0
        text << (acc & 255).chr
        acc >>= 8
        n -= 8
      end
      text
    end

    # A Huffman code's description: the weights of all symbols but the last used one, four bits each or with a code of their
    # own; nil when neither can say them
    def weights(weight)
      n = weight.size - 1
      if n <= 128
        text = (127 + n).chr
        i = 0
        while i < n
          text << (weight[i] << 4 | (i + 1 < n ? weight[i + 1] : 0)).chr
          i += 2
        end
        return text
      end
      packed = coded_weights(weight, n)
      return nil if packed.nil? || packed.bytesize >= 128
      text = packed.bytesize.chr
      text << packed
    end

    def coded_weights(weight, n)
      counts = Array.new(12, 0)
      n.times { |i| counts[weight[i]] += 1 }
      top = 11
      top -= 1 while counts[top] == 0
      return nil if counts.count { |c| c > 0 } < 2
      norm = normalized(counts, top, n, 64)
      return nil if norm.max >= 64
      fse = Fse.new(norm, 6)
      text = normal_counts(norm, 6)
      # two states take turns, from the last weight to the first
      words = []
      acc = 0
      held = 0
      put = lambda do |value, bits|
        acc |= (value & (1 << bits) - 1) << held
        held += bits
        if held >= 32
          words << (acc & 0xffffffff)
          acc >>= 32
          held -= 32
        end
      end
      states = [0, 0]
      states[(n - 1) & 1] = fse.first(weight[n - 1])
      states[(n - 2) & 1] = fse.first(weight[n - 2])
      i = n - 3
      while i >= 0
        s = weight[i]
        k = i & 1
        value = states[k]
        bits = (value + fse.delta_bits[s]) >> 16
        put.call(value, bits)
        states[k] = fse.states[(value >> bits) + fse.delta_state[s]]
        i -= 1
      end
      put.call(states[1], 6)
      put.call(states[0], 6)
      text << closed(words, acc, held)
    end

    # The description of the counts of a finite state entropy code
    def normal_counts(norm, log)
      acc = log - 5
      held = 4
      left = (1 << log) + 1
      threshold = 1 << log
      width = log + 1
      s = 0
      zero = false
      put = lambda do |value, bits|
        acc |= value << held
        held += bits
      end
      while s < norm.size && left > 1
        if zero
          start = s
          s += 1 while s < norm.size && norm[s] == 0
          break if s == norm.size
          while s >= start + 24
            start += 24
            put.call(0xffff, 16)
          end
          while s >= start + 3
            start += 3
            put.call(3, 2)
          end
          put.call(s - start, 2)
        end
        count = norm[s]
        s += 1
        most = 2 * threshold - 1 - left
        left -= count < 0 ? -count : count
        count += 1
        count += most if count >= threshold
        put.call(count, count < most ? width - 1 : width)
        zero = count == 1
        while left < threshold
          width -= 1
          threshold >>= 1
        end
      end
      text = "".b
      while held > 0
        text << (acc & 255).chr
        acc >>= 8
        held -= 8
      end
      text
    end

    # counts[0..top], of n in all, made to add up to `size`, each that is not 0 to 1 at least
    def normalized(counts, top, n, size)
      norm = Array.new(top + 1) { |s| counts[s] == 0 ? 0 : [(counts[s] * size + n / 2) / n, 1].max }
      spare = size - norm.sum
      while spare != 0
        most = norm.index(norm.max)
        step = spare > 0 || norm[most] + spare >= 1 ? spare : 1 - norm[most]
        norm[most] += step
        spare -= step
      end
      norm
    end

    # [mode, description, encoder] of a sequences' code whose counts add up to n; `most` is the largest log that the format takes
    def table(counts, n, most)
      top = counts.size - 1
      top -= 1 while counts[top] == 0
      if counts[top] == n # one code only: its number says it
        norm = Array.new(top + 1, 0)
        norm[top] = 1
        return [1, top.chr, Fse.new(norm, 0)]
      end
      log = 5
      log += 1 while log < most && n >> (log + 1) != 0
      log = 6 if log < 6 # (room for every code, as there are 53 at most)
      norm = normalized(counts, top, n, 1 << log)
      [2, normal_counts(norm, log), Fse.new(norm, log)]
    end

    # The sequences section
    def sequences(seqs)
      n = seqs.size / 3
      text = "".b
      if n < 128
        text << n.chr
      elsif n < 0x7f00
        text << ((n >> 8) + 128).chr << (n & 255).chr
      else
        text << 255.chr << [n - 0x7f00].pack("v")
      end
      return text if n == 0
      ll_base = Zstd::LL_BASE
      ml_base = Zstd::ML_BASE
      lls = Array.new(n, 0)
      mls = Array.new(n, 0)
      ofs = Array.new(n, 0)
      offsets = Array.new(n, 0)
      ll_count = Array.new(36, 0)
      ml_count = Array.new(53, 0)
      of_count = Array.new(32, 0)
      previous = @last
      q = 0
      while q < n
        run = seqs[3 * q]
        length = seqs[3 * q + 1]
        distance = seqs[3 * q + 2]
        lc = run < 64 ? LL_CODE[run] : 0
        if run >= 64
          lc = 25
          lc += 1 while lc < 35 && run >= ll_base[lc + 1]
        end
        mc = length < 131 ? ML_CODE[length - 3] : 0
        if length >= 131
          mc = 43
          mc += 1 while mc < 52 && length >= ml_base[mc + 1]
        end
        # 1 says the last offset again, after some literals; others are the distance and 3 (the other two kept are not used)
        offset = distance == previous && run > 0 ? 1 : distance + 3
        previous = distance
        oc = 0
        oc += 1 while offset >> (oc + 1) != 0
        lls[q] = lc
        mls[q] = mc
        ofs[q] = oc
        offsets[q] = offset
        ll_count[lc] += 1
        ml_count[mc] += 1
        of_count[oc] += 1
        q += 1
      end
      @last = previous
      ll_mode, ll_text, ll = table(ll_count, n, 9)
      of_mode, of_text, of = table(of_count, n, 8)
      ml_mode, ml_text, ml = table(ml_count, n, 9)
      text << (ll_mode << 6 | of_mode << 4 | ml_mode << 2).chr << ll_text << of_text << ml_text
      ll_bits = ll.delta_bits
      ll_next = ll.delta_state
      ll_states = ll.states
      of_bits = of.delta_bits
      of_next = of.delta_state
      of_states = of.states
      ml_bits = ml.delta_bits
      ml_next = ml.delta_state
      ml_states = ml.states
      ll_extra = Zstd::LL_BITS
      ml_extra = Zstd::ML_BITS
      words = []
      acc = 0
      held = 0
      q = n - 1
      ll_at = ll.first(lls[q])
      of_at = of.first(ofs[q])
      ml_at = ml.first(mls[q])
      while q >= 0
        lc = lls[q]
        mc = mls[q]
        oc = ofs[q]
        if q < n - 1
          bits = (of_at + of_bits[oc]) >> 16
          acc |= (of_at & (1 << bits) - 1) << held
          held += bits
          of_at = of_states[(of_at >> bits) + of_next[oc]]
          bits = (ml_at + ml_bits[mc]) >> 16
          acc |= (ml_at & (1 << bits) - 1) << held
          held += bits
          ml_at = ml_states[(ml_at >> bits) + ml_next[mc]]
          bits = (ll_at + ll_bits[lc]) >> 16
          acc |= (ll_at & (1 << bits) - 1) << held
          held += bits
          ll_at = ll_states[(ll_at >> bits) + ll_next[lc]]
          if held >= 32
            words << (acc & 0xffffffff)
            acc >>= 32
            held -= 32
          end
        end
        acc |= (seqs[3 * q] - ll_base[lc]) << held
        held += ll_extra[lc]
        acc |= (seqs[3 * q + 1] - ml_base[mc]) << held
        held += ml_extra[mc]
        if held >= 32
          words << (acc & 0xffffffff)
          acc >>= 32
          held -= 32
        end
        acc |= (offsets[q] - (1 << oc)) << held
        held += oc
        if held >= 32
          words << (acc & 0xffffffff)
          acc >>= 32
          held -= 32
        end
        q -= 1
      end
      acc |= (ml_at & (1 << ml.log) - 1) << held
      held += ml.log
      acc |= (of_at & (1 << of.log) - 1) << held
      held += of.log
      acc |= (ll_at & (1 << ll.log) - 1) << held
      held += ll.log
      while held >= 32
        words << (acc & 0xffffffff)
        acc >>= 32
        held -= 32
      end
      text << closed(words, acc, held)
    end
  end
end
