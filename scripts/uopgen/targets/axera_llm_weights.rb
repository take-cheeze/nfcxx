# frozen_string_literal: true
# Axera AX650 `pulsar2 llm_build` binary weight encoder & decoder in Ruby.
#
# Ports llm_build_dtype_analysis.py (s4, s8, fp16, bf16, fp8_e4m3, fp8_e5m2):
# per-row quantizers, nibble-plane offsets, 544-column block splitting,
# Q16.16 `-sum(q)/2` + float32 scale tails, encode_block/decode_block,
# encode_matrix, and dedup_blocks.
module UopGen
  module AxeraLLMWeights
    class Error < StandardError; end

    ROW_BLOCK = 32
    CHUNK = 18
    CHUNK_COLS = 2 * CHUNK
    COL_BLOCK = 544
    WEIGHT_TYPES = %w[s4 s8 fp16 bf16 fp8_e4m3 fp8_e5m2].freeze
    FLOAT_TYPES = %w[fp16 bf16 fp8_e4m3 fp8_e5m2].freeze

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

    # Per-row symmetric quantizer used by llm_build for s8/s4.
    # rows: Array of Array<Float> (shape [R, cin]).
    def self.quantize_int(rows, bits)
      raise Error, "bits must be 4 or 8" unless [4, 8].include?(bits)

      half = 1 << (bits - 1)
      scales = []
      qs = rows.map do |row|
        peak = row.max_by { |v| v.abs } || 0.0
        peak_f32 = f32_round(peak)
        sc = f32_round(-peak_f32 / half.to_f)
        scales << sc
        if sc.zero?
          Array.new(row.size, 0)
        else
          row.map do |v|
            vf = f32_round(v)
            q = (f32_round(vf / sc) + 0.5).floor
            q.clamp(-half, half - 1)
          end
        end
      end
      [qs, scales]
    end

    def self.round_mantissa(val, mant, emin, maxv)
      x = val.to_f
      return 0.0 if x.zero?

      a = x.abs
      e = [Math.log2([a, 1e-300].max).floor, emin].max
      step = 2.0**(e - mant)
      mag = [rne_i64(a / step) * step, maxv].min
      f32_round(x < 0 ? -mag : mag)
    end

    def self.round_float_val(val, weight_type)
      v = f32_round(val)
      case weight_type
      when "fp16"
        round_mantissa(v, 10, -14, 65_504.0)
      when "bf16"
        u = [v].pack("e").unpack1("V")
        u = (u + 0x7fff + ((u >> 16) & 1)) & 0xffff_0000
        [u].pack("V").unpack1("e")
      when "fp8_e4m3"
        round_mantissa(v, 3, -6, 448.0)
      when "fp8_e5m2"
        round_mantissa(v, 2, -14, 57_344.0)
      else
        raise Error, "unsupported float weight_type #{weight_type.inspect}"
      end
    end

    def self.chunks(cin)
      (cin + CHUNK_COLS - 1) / CHUNK_COLS
    end

    def self.s8_row_bytes(cin)
      2 * CHUNK * chunks(cin)
    end

    def self.s4_row_bytes(cin)
      CHUNK * chunks(cin)
    end

    def self.s8_offset(row, col, cin)
      a = 4 * CHUNK * chunks(cin)
      r = row % ROW_BLOCK
      off = a * (r % 16) + 2 * CHUNK * (r / 16) + 4 * CHUNK * (col / CHUNK_COLS) + (col % CHUNK_COLS) / 2
      [off, 4 * (col % 2)]
    end

    def self.s4_offset(row, col, cin)
      r = row % ROW_BLOCK
      per_pair = 2 * s4_row_bytes(cin)
      off = per_pair * (r / 2) + CHUNK * (r % 2) + 2 * CHUNK * (col / CHUNK_COLS) + (col % CHUNK_COLS) / 2
      [off, 4 * (col % 2)]
    end

    def self.float_offset(row, col)
      4 * (col * ROW_BLOCK + (row % ROW_BLOCK))
    end

    def self.column_blocks(cin)
      raise Error, "cin must be positive" unless cin > 0

      n, first = cin.divmod(COL_BLOCK)
      (first.zero? ? [] : [first]) + Array.new(n, COL_BLOCK)
    end

    def self.part_bytes(weight_type, width)
      if weight_type == "s8"
        16 * 4 * CHUNK * chunks(width) + 512
      else
        ROW_BLOCK * s4_row_bytes(width) + 384
      end
    end

    def self.block_bytes(weight_type, cin)
      raise Error, "unknown weight_type #{weight_type.inspect}" unless WEIGHT_TYPES.include?(weight_type)
      return 4 * ROW_BLOCK * cin if FLOAT_TYPES.include?(weight_type)

      column_blocks(cin).sum { |w| part_bytes(weight_type, w) }
    end

    def self.encode_part(q_rows, scales, weight_type)
      bits = weight_type == "s8" ? 8 : 4
      width = q_rows[0].size
      padded = CHUNK_COLS * chunks(width)
      zp = 1 << (bits - 1)
      body_len = part_bytes(weight_type, width) - (bits == 8 ? 512 : 384)
      body = Array.new(body_len, 0)

      ROW_BLOCK.times do |r|
        padded.times do |c|
          code = zp + (c < width ? q_rows[r][c] : 0)
          off, sh = bits == 8 ? s8_offset(r, c, width) : s4_offset(r, c, width)
          body[off] += (code & 15) << sh
          body[off + CHUNK] += (code >> 4) << sh if bits == 8
        end
      end

      sum_words = bits == 8 ? 2 : 1
      sums = +"".b
      ROW_BLOCK.times do |r|
        q16 = (-q_rows[r].sum * (1 << 15)) & 0xffff_ffff
        sums << [q16].pack("V")
        sums << "\x00\x00\x00\x00".b if sum_words == 2
      end

      body.pack("C*") + sums + ("\x00".b * 128) + scales.pack("e*")
    end

    # Encodes one 32-row block [32, cin] into exact llm_build bytes.
    def self.encode_block(rows, weight_type)
      raise Error, "unknown weight_type #{weight_type.inspect}" unless WEIGHT_TYPES.include?(weight_type)
      raise Error, "expected #{ROW_BLOCK} rows, got #{rows.size}" unless rows.size == ROW_BLOCK

      cin = rows[0].size
      if FLOAT_TYPES.include?(weight_type)
        out = Array.new(ROW_BLOCK * cin, 0.0)
        ROW_BLOCK.times do |r|
          cin.times { |c| out[c * ROW_BLOCK + r] = round_float_val(rows[r][c], weight_type) }
        end
        return out.pack("e*")
      end

      qs, scales = quantize_int(rows, weight_type == "s8" ? 8 : 4)
      out = +"".b
      start = 0
      column_blocks(cin).each do |width|
        sub_q = qs.map { |row| row[start, width] }
        out << encode_part(sub_q, scales, weight_type)
        start += width
      end
      out
    end

    # Inverse of encode_block.
    def self.decode_block(data, weight_type, cin)
      raw = data.b
      if FLOAT_TYPES.include?(weight_type)
        vals = raw.byteslice(0, block_bytes(weight_type, cin)).unpack("e*")
        rows = Array.new(ROW_BLOCK) { |r| Array.new(cin) { |c| vals[c * ROW_BLOCK + r] } }
        return { values: rows }
      end

      bits = weight_type == "s8" ? 8 : 4
      zp = 1 << (bits - 1)
      stride = bits == 8 ? 8 : 4
      qs = Array.new(ROW_BLOCK) { [] }
      rowsums = Array.new(ROW_BLOCK) { [] }
      scales = nil
      pos = 0

      column_blocks(cin).each do |width|
        ROW_BLOCK.times do |r|
          width.times do |c|
            off, sh = bits == 8 ? s8_offset(r, c, width) : s4_offset(r, c, width)
            code = (raw.getbyte(pos + off) >> sh) & 15
            code |= ((raw.getbyte(pos + off + CHUNK) >> sh) & 15) << 4 if bits == 8
            qs[r] << (code - zp)
          end
        end
        p_bytes = part_bytes(weight_type, width)
        tail = pos + p_bytes - (bits == 8 ? 512 : 384)
        ROW_BLOCK.times do |r|
          q16 = raw.byteslice(tail + r * stride, 4).unpack1("l<")
          rowsums[r] << (q16 / 65_536.0)
        end
        s0 = tail + ROW_BLOCK * stride + 128
        scales = raw.byteslice(s0, 4 * ROW_BLOCK).unpack("e*")
        pos += p_bytes
      end

      { q: qs, scale: scales, rowsum: rowsums }
    end

    def self.encode_matrix(rows, weight_type)
      raise Error, "out_features #{rows.size} must be a multiple of #{ROW_BLOCK}" unless (rows.size % ROW_BLOCK).zero?

      (0...rows.size).step(ROW_BLOCK).map { |r0| encode_block(rows[r0, ROW_BLOCK], weight_type) }
    end

    # Deduplicates byte-identical 32-row blocks in first-seen order.
    def self.dedup_blocks(blocks)
      seen = {}
      blocks.select do |b|
        if seen[b]
          false
        else
          seen[b] = true
          true
        end
      end
    end
  end
end
