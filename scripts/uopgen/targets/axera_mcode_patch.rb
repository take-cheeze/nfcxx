# frozen_string_literal: true
# Axera AX650 byte-level MCode scale, zero-point, and reg=8 pool patchers in Ruby.
#
# Ports the pure byte-level MCode patching primitives from
# onnx-simplifier/scripts/axera/tiny_emit.py with zero ONNX/NumPy/Pulsar2 dependency.
module UopGen
  module AxeraMCodePatch
    class Error < StandardError; end

    REG8_QUAD_CANDIDATES = [
      "\x33\x00\x20".b,
      "\x23\x00\x40".b,
      "\x23\x00\x30".b,
      "\x23\x00\x10".b
    ].freeze

    REG8_QUAD_ANCHOR = "\xa2\x00\x00\x00\x12\x00\x00\x00".b.freeze

    def self.find_all(mcode, pattern)
      mc = mcode.b
      pat = pattern.b
      raise Error, "cannot search for an empty pattern" if pat.empty?

      hits = []
      start = 0
      while (idx = mc.index(pat, start))
        hits << idx
        start = idx + 1
      end
      hits
    end

    def self.pack_f32(val)
      [val.to_f].pack("e")
    end

    # Offsets of every little-endian float32 occurrence of `scale` in `mcode`.
    def self.find_scale_words(mcode, scale)
      find_all(mcode, pack_f32(scale))
    end

    # Pulsar2 MinMax output scale formula: (max - min) / 255.0 in float64.
    def self.minmax_scale(samples)
      lo = nil
      hi = nil
      samples.each do |sample|
        flat = sample.is_a?(Array) ? sample.flatten : [sample]
        next if flat.empty?

        flat.each do |v|
          f = v.to_f
          lo = f if lo.nil? || f < lo
          hi = f if hi.nil? || f > hi
        end
      end
      raise Error, "minmax_scale requires at least one sample" if lo.nil?

      (hi - lo) / 255.0
    end

    # Replace every float32 occurrence of `old_scale` with `new_scale`.
    def self.emit_neg(reference_mcode, old_scale, new_scale)
      new_word = pack_f32(new_scale)
      offsets = find_scale_words(reference_mcode, old_scale)
      raise Error, "scale #{old_scale.inspect} occurs nowhere: wrong reference?" if offsets.empty?

      out = reference_mcode.b.dup
      offsets.each { |off| out[off, 4] = new_word }
      out
    end

    # Offsets where `pattern` occurs as exactly `count` copies on a `stride` grid.
    def self.strided_run(mcode, pattern, stride, count = 4)
      hits = find_all(mcode, pattern)
      ok = hits.size == count && hits.each_cons(2).all? { |a, b| b - a == stride }
      raise Error, "pattern #{pattern.unpack1('H*')} hits #{hits.inspect}: not a stride-#{stride} x#{count} run" unless ok

      hits
    end

    # Rewrite a two-input Mul stream's input-side scale families:
    # - site A (stride-8 x4): f32(1/x_scale)
    # - site C (stride-8 x4): f32(z_scale/(x_scale*y_scale))
    # - site B (stride-7 x4 full or stride-6 x4 low-3-byte short): f32(1/y_scale)
    def self.patch_mul_scales(reference_mcode, old_scales, new_scales)
      old_x, old_y, old_z = old_scales.map(&:to_f)
      new_x, new_y, new_z = new_scales.map(&:to_f)
      edits = []

      locate = lambda do |old_val, new_val, stride, width = 4|
        old_pat = pack_f32(old_val).byteslice(0, width)
        new_pat = pack_f32(new_val).byteslice(0, width)
        strided_run(reference_mcode, old_pat, stride).each { |off| edits << [off, new_pat] }
      end

      locate.call(1.0 / old_x, 1.0 / new_x, 8)
      locate.call(old_z / (old_x * old_y), new_z / (new_x * new_y), 8)
      begin
        locate.call(1.0 / old_y, 1.0 / new_y, 7)
      rescue Error
        locate.call(1.0 / old_y, 1.0 / new_y, 6, 3)
      end

      out = reference_mcode.b.dup
      edits.each { |off, new_pat| out[off, new_pat.bytesize] = new_pat }
      out
    end

    # Rewrite Mul's bare-03 output scale quad (`03 <f32> 81 <tag2>` x4 stride 7).
    def self.patch_mul_output_quad(reference_mcode, old_z_scale, new_z_scale)
      mc = reference_mcode.b
      old_pat = pack_f32(old_z_scale)
      new_pat = pack_f32(new_z_scale)
      hits = strided_run(mc, old_pat, 7)
      hits.each do |off|
        lead = off > 0 ? mc.getbyte(off - 1) : nil
        tag1 = mc.getbyte(off + 4)
        unless lead == 0x03 && tag1 == 0x81
          raise Error, "quad @#{off}: frame #{lead&.to_s(16)}/#{tag1&.to_s(16)} is not 03../81"
        end
      end
      out = mc.dup
      hits.each { |off| out[off, 4] = new_pat }
      out
    end

    # Rewrite generalized output-scale quad for Gemm/Conv/MatMul (`05 50 0f` lead-in) or Mul (`03`).
    def self.patch_output_quad(reference_mcode, old_z_scale, new_z_scale)
      mc = reference_mcode.b
      old_pat = pack_f32(old_z_scale)
      new_pat = pack_f32(new_z_scale)
      hits = strided_run(mc, old_pat, 7)
      lead_in = hits[0] >= 3 ? mc.byteslice(hits[0] - 3, 3) : "".b
      has_lead_in = (lead_in == "\x05\x50\x0f".b)
      if !has_lead_in && (hits[0] < 1 || mc.getbyte(hits[0] - 1) != 0x03)
        raise Error, "quad @#{hits[0]}: lead-in #{lead_in.unpack1('H*')} is neither 05500f nor bare 03"
      end
      hits.each do |off|
        raise Error, "quad @#{off}: tail byte #{mc.getbyte(off + 4)&.to_s(16)} is not 81" unless mc.getbyte(off + 4) == 0x81
      end
      out = mc.dup
      hits.each { |off| out[off, 4] = new_pat }
      out
    end

    # Rewrite site A's full-form reciprocal input scale (`<f32(1/x_scale)>` x4 stride 8).
    def self.patch_site_a(reference_mcode, old_x_scale, new_x_scale)
      old_pat = pack_f32(1.0 / old_x_scale.to_f)
      new_pat = pack_f32(1.0 / new_x_scale.to_f)
      hits = strided_run(reference_mcode, old_pat, 8)
      out = reference_mcode.b.dup
      hits.each { |off| out[off, 4] = new_pat }
      out
    end

    # Patch scale fields in a Reshape+Gather stream (requires input/output scale equality).
    def self.patch_reshape_gather_scales(reference_mcode, old_x_scale, new_x_scale, old_z_scale, new_z_scale)
      scales = {
        old_x_scale: old_x_scale.to_f, old_z_scale: old_z_scale.to_f,
        new_x_scale: new_x_scale.to_f, new_z_scale: new_z_scale.to_f
      }
      words = {}
      scales.each do |name, val|
        raise Error, "#{name} must be finite and positive: #{val.inspect}" unless val.finite? && val > 0.0

        words[name] = pack_f32(val)
      end
      raise Error, "reference Reshape+Gather input/output scales must match" unless words[:old_x_scale] == words[:old_z_scale]
      raise Error, "target Reshape+Gather input/output scales must match" unless words[:new_x_scale] == words[:new_z_scale]

      out = patch_site_a(reference_mcode, old_x_scale, new_x_scale)
      patch_output_quad(out, old_z_scale, new_z_scale)
    end

    # Returns "short" when f32(1/a_scale) high byte is 0x42 ([32, 128)), else "full".
    def self.matmul_a_quad_form(a_scale)
      pack_f32(1.0 / a_scale.to_f).getbyte(3) == 0x42 ? "short" : "full"
    end

    # Rewrite MatMul's rank-3 batched A quad within a single encoding form ("short" or "full").
    def self.patch_matmul_a_scale(reference_mcode, old_a_scale, new_a_scale)
      old_form = matmul_a_quad_form(old_a_scale)
      new_form = matmul_a_quad_form(new_a_scale)
      if old_form != new_form
        raise Error, "cannot patch MatMul A quad across forms (#{old_form} -> #{new_form})"
      end

      mc = reference_mcode.b
      if old_form == "full"
        old_pat = pack_f32(1.0 / old_a_scale.to_f)
        new_pat = pack_f32(1.0 / new_a_scale.to_f)
        hits = strided_run(mc, old_pat, 7)
        out = mc.dup
        hits.each { |off| out[off, 4] = new_pat }
        return out
      end

      old_pat = pack_f32(1.0 / old_a_scale.to_f).byteslice(0, 3)
      new_pat = pack_f32(1.0 / new_a_scale.to_f).byteslice(0, 3)
      hits = find_all(mc, old_pat)
      hit_set = hits.each_with_object({}) { |h, m| m[h] = true }
      run = []
      hits.each do |start|
        cand = [start]
        i = start + 6
        while hit_set[i]
          cand << i
          i += 6
        end
        if cand.size == 4
          run = cand
          break
        end
      end
      raise Error, "short-form A quad for #{old_a_scale.inspect} not found as a stride-6 x4 run" unless run.size == 4

      out = mc.dup
      run.each { |off| out[off, 3] = new_pat }
      out
    end

    # Rewrite literal-byte zp_x unit (`02 10 1b <zp_x> 83 36`) in Mul or Conv streams.
    def self.patch_mul_zp_x(reference_mcode, old_zp_x, new_zp_x)
      unless old_zp_x.is_a?(Integer) && old_zp_x.between?(0, 255) && new_zp_x.is_a?(Integer) && new_zp_x.between?(0, 255)
        raise Error, "zp_x must be a uint8: old=#{old_zp_x.inspect} new=#{new_zp_x.inspect}"
      end

      old_unit = "\x02\x10\x1b".b + [old_zp_x].pack("C") + "\x83\x36".b
      hits = find_all(reference_mcode, old_unit)
      raise Error, "literal zp_x unit for #{old_zp_x} not found exactly once (found #{hits.size})" unless hits.size == 1

      out = reference_mcode.b.dup
      out.setbyte(hits[0] + 3, new_zp_x)
      out
    end

    def self.patch_conv_zp_x(reference_mcode, old_zp_x, new_zp_x)
      patch_mul_zp_x(reference_mcode, old_zp_x, new_zp_x)
    end

    # Gemm/MatMul bank 0x81 field=192 V-record operand predicted from contraction dim K.
    def self.bank81_field192_operand(k)
      raise Error, "k must be a positive integer dividing 1024" unless k.is_a?(Integer) && k > 0 && k <= 1024

      "\x4c\x05".b + [1024 / k - 1].pack("C")
    end

    # Rewrite MatMul's 4-slot reg=8 pool group in place from its stable anchor.
    def self.emit_matmul_reg8_quad(reference_mcode, permutation)
      perm = permutation.map(&:b)
      if perm.size != 4 || perm.uniq.sort != REG8_QUAD_CANDIDATES.sort
        raise Error, "permutation must contain each of the 4 REG8_QUAD_CANDIDATES exactly once"
      end

      hits = find_all(reference_mcode, REG8_QUAD_ANCHOR)
      raise Error, "reg=8 quad anchor found #{hits.size} times, expected 1" unless hits.size == 1

      anchor = hits[0]
      out = reference_mcode.b.dup
      [anchor + 8, anchor + 16, anchor + 24].zip(perm[0, 3]).each do |off, cand|
        out[off + 4, 3] = cand
      end
      s_off = anchor + 33
      out[s_off + 1, 3] = perm[3]
      out
    end
  end
end
