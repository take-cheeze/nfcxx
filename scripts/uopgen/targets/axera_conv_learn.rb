# frozen_string_literal: true
# Axera AX650 Conv bit-permutation table learner & bias-aware requant emitter in Ruby.
#
# Ports emitter.py's learn / collisions / emit_table / weight_scales and
# conv_bias_requant.py's requant_block_with_bias / emit_conv_table.
module UopGen
  module AxeraConvLearn
    class Error < StandardError; end

    CONST = -1

    def self.f32_round(v)
      [v.to_f].pack("e").unpack1("e")
    end

    def self.rne_i64(x)
      f = x.floor
      fr = x - f
      if fr > 0.5
        f + 1
      elsif fr < 0.5
        f
      else
        f.even? ? f : f + 1
      end
    end

    # Unpacks a binary string or byte array into LSB-first bit array (0/1).
    def self.unpack_bits(bytes)
      raw = bytes.is_a?(String) ? bytes.bytes : bytes
      out = Array.new(raw.size * 8)
      raw.each_with_index do |b, i|
        base = i * 8
        8.times { |k| out[base + k] = (b >> k) & 1 }
      end
      out
    end

    def self.pack_bits(bits)
      raise Error, "bit length must be a multiple of 8" unless (bits.size % 8).zero?

      n = bits.size / 8
      out = Array.new(n, 0)
      n.times do |i|
        base = i * 8
        v = 0
        8.times { |k| v |= (bits[base + k] & 1) << k }
        out[i] = v
      end
      out.pack("C*")
    end

    # Builds one integer signature per bit column across all samples (arbitrary-precision Ruby Integer).
    def self.signatures(samples)
      raise Error, "need at least one sample" if samples.empty?

      bit_rows = samples.map { |s| unpack_bits(s) }
      nbits = bit_rows[0].size
      raise Error, "samples must have equal byte length" unless bit_rows.all? { |r| r.size == nbits }

      sigs = Array.new(nbits, 0)
      bit_rows.each_with_index do |row, s_idx|
        mask = 1 << s_idx
        nbits.times { |c| sigs[c] |= mask if row[c] == 1 }
      end
      sigs
    end

    # Learns each table bit's source code-bit index from k builds of one Conv shape.
    # Returns { origin: Array<Integer>, const: Array<Integer>, ambiguous: Array<Integer> }.
    def self.learn(code_samples, table_samples)
      raise Error, "need one table per code sample" unless code_samples.size == table_samples.size

      n = code_samples.size
      all_zero = 0
      all_one = (1 << n) - 1

      code_sig = signatures(code_samples)
      lookup = {}
      code_sig.each_with_index do |sig, idx|
        next if sig == all_zero || sig == all_one

        lookup[sig] ||= idx
      end

      table_sig = signatures(table_samples)
      origin = Array.new(table_sig.size, CONST)
      const = Array.new(table_sig.size, 0)
      ambiguous = []

      table_sig.each_with_index do |sig, i|
        if sig == all_zero
          const[i] = 0
        elsif sig == all_one
          const[i] = 1
        elsif (hit = lookup[sig])
          origin[i] = hit
        else
          ambiguous << i
        end
      end

      { origin: origin, const: const, ambiguous: ambiguous }
    end

    # Counts how many learned code-bit sources collide with another code bit across the samples.
    def self.collisions(code_samples, origin)
      n = code_samples.size
      all_zero = 0
      all_one = (1 << n) - 1
      sig = signatures(code_samples)
      counts = Hash.new(0)
      sig.each { |s| counts[s] += 1 unless s == all_zero || s == all_one }

      used_sigs = {}
      origin.each do |u|
        next if u == CONST

        used_sigs[sig[u]] = true
      end
      used_sigs.keys.sum { |s| counts[s] - 1 }
    end

    # Rewrites reference_table bytes using learned origin map and new uint8 codes.
    def self.emit_table(reference_table, origin, codes)
      t_bits = unpack_bits(reference_table)
      raise Error, "origin size mismatch" unless origin.size == t_bits.size

      c_bits = unpack_bits(codes)
      origin.each_with_index do |src, i|
        t_bits[i] = c_bits[src] if src != CONST
      end
      pack_bits(t_bits)
    end

    # Per-output-channel Conv weight quantization (step = max|w_c| / 127.5, offset +128).
    # w_channels: Array of Cout arrays (each containing Cin*Kh*Kw floats).
    def self.conv_codes_and_scales(w_channels, bits: 8)
      half = 1 << (bits - 1)
      denom = half.to_f - 0.5
      scales = []
      codes = []
      w_channels.each do |ch|
        peak = ch.map { |v| f32_round(v).abs }.max || 0.0
        step = peak.zero? ? 1.0 : f32_round(peak / denom)
        scales << step
        ch.each do |v|
          q = rne_i64(f32_round(v) / step).clamp(-half, half - 1) + half
          codes << q
        end
      end
      { codes: codes.pack("C*"), scales: scales }
    end

    # Bias-aware per-channel requantization block (conv_bias_requant.py):
    #   m[c]    = f32(x_scale * w_scale[c] / y_scale)
    #   bias[c] = f32(y_zero - x_zero * sum(q_c) * m[c] + bias_c / y_scale)
    # Returns packed little-endian float32 bytes: [bias[0..Cout-1], m[0..Cout-1]].
    def self.requant_block_with_bias(codes_per_channel, x_scale:, x_zero:, y_scale:, y_zero:, w_scales:, bias:)
      cout = codes_per_channel.size
      raise Error, "w_scales/bias size mismatch" unless w_scales.size == cout && bias.size == cout

      xs = f32_round(x_scale)
      ys = f32_round(y_scale)
      ms = []
      biases = []
      cout.times do |c|
        q_sum = codes_per_channel[c].sum { |u| u - 128 }
        m = f32_round(f32_round(xs * f32_round(w_scales[c])) / ys)
        b_term = f32_round(y_zero.to_f - x_zero.to_f * q_sum.to_f * m + f32_round(bias[c]) / ys)
        ms << m
        biases << b_term
      end
      (biases + ms).pack("e*")
    end

    # Full Conv npu_params emitter combining bit-permutation weight placement + bias requant block.
    def self.emit_conv_table(reference_table, origin, w_channels, bias,
                             x_scale:, x_zero:, y_scale:, y_zero:, block_at:, block_len:)
      q = conv_codes_and_scales(w_channels)
      table = emit_table(reference_table, origin, q[:codes]).dup
      inner = w_channels[0].size
      codes_arr = q[:codes].bytes
      codes_per_ch = w_channels.size.times.map { |c| codes_arr[c * inner, inner] }
      blk = requant_block_with_bias(codes_per_ch, x_scale: x_scale, x_zero: x_zero,
                                                  y_scale: y_scale, y_zero: y_zero,
                                                  w_scales: q[:scales], bias: bias)
      raise Error, "block_len exceeds requant block size" if block_len > blk.bytesize

      table[block_at, block_len] = blk.byteslice(0, block_len)
      table
    end
  end
end
