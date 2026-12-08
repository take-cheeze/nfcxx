# frozen_string_literal: true

# Reference-stream MCode patchers (onnx-simplifier scripts/axera/tiny_emit.py, all but the tinygrad
# `trace_*` matchers).
#
# Each function takes a compiled reference stream and rewrites one decoded field family in place, by value:
# output and input scales, zero points, MatMul/Conv/Gemm `reg=8` candidate pools, and the tail-vector header
# word after a length-changing edit. A missing or ambiguous family raises Axera::Error instead of patching
# part of it. What each family is, and what each patch has (and has not) been checked against, is in
# tiny_emit.py's docstrings; the summary is in docs/notes/uop-axera.md.
module UopGen
  module Axera
    def self.f32_word(x) = [x.to_f].pack("e")

    # Every (possibly overlapping) offset of pattern in mc.
    def self.mcode_find_all(mc, pattern)
      raise Error, "cannot search for an empty pattern" if pattern.empty?
      mc = mc.b
      pattern = pattern.b
      hits = []
      start = 0
      while (found = mc.index(pattern, start))
        hits << found
        start = found + 1
      end
      hits
    end

    def self.find_scale_words(mc, scale) = mcode_find_all(mc, f32_word(scale))

    # Pulsar2's MinMax output scale, (max - min) / 255 over every calibration sample (in double).
    def self.minmax_scale(samples)
      vals = samples.flat_map { |s| Array(s).flatten }.map(&:to_f)
      raise Error, "minmax_scale requires at least one sample" if vals.empty?
      (vals.max - vals.min) / 255.0
    end

    def self.emit_neg(reference, old_scale, new_scale)
      offsets = find_scale_words(reference, old_scale)
      raise Error, "scale #{old_scale} occurs nowhere: wrong reference?" if offsets.empty?
      out = reference.b.dup
      word = f32_word(new_scale)
      offsets.each { |off| out[off, 4] = word }
      out
    end

    def self.decode_stream(reference)
      lo, hi = mcode_stream_bounds(reference)
      mcode_decode(reference, start: lo, stop: hi, **MCODE_FULL_RULE)
    end

    def self.patch_additive_output_scale(reference, old_y_scale, new_y_scale, op_name)
      unless [old_y_scale, new_y_scale].all? { |s| s.to_f.finite? && s.to_f > 0.0 }
        raise Error, "#{op_name} output scales must be finite and positive"
      end
      old_word = f32_word(old_y_scale)
      fields = decode_stream(reference).select do |r|
        r["kind"] == "V" && r["verb"] == 0xA1 && r["bank"] == 15 && [96, 112, 128].include?(r["field"]) && r["operand"] == old_word
      end
      unless fields.map { |r| r["field"] }.sort == [96, 112, 128]
        raise Error, "#{op_name} mcode must contain exactly one output-scale operand at fields 96, 112 and 128"
      end
      out = reference.b.dup
      fields.each { |r| out[r["at"] + 4, 4] = f32_word(new_y_scale) }
      out
    end

    def self.emit_add(reference, old_y_scale, new_y_scale) = patch_additive_output_scale(reference, old_y_scale, new_y_scale, "Add")
    def self.patch_sub_output_scale(reference, old_y_scale, new_y_scale) = patch_additive_output_scale(reference, old_y_scale, new_y_scale, "Sub")

    def self.zero_point_args!(values, what)
      raise Error, "#{what} must be integers in [0, 255]" unless values.all? { |v| v.is_a?(Integer) && (0..255).cover?(v) }
    end

    # Rewrites the last payload byte of the one S record at (reg, tag) whose payload ends in old.
    def self.patch_s_record_last_byte(reference, reg, tag, old, new, what)
      matches = decode_stream(reference).select do |r|
        r["kind"] == "S" && r["reg"] == reg && r["tag"] == tag && r["payload"].getbyte(-1) == old
      end
      raise Error, "expected one #{what} at reg=#{reg}/tag=#{tag}, found #{matches.size}" unless matches.size == 1
      out = reference.b.dup
      out.setbyte(matches[0]["at"] + matches[0]["p"] + 1, new)
      out
    end

    def self.patch_elementwise_output_zero_point(reference, old_zp_y, new_zp_y, op_name)
      zero_point_args!([old_zp_y, new_zp_y], "#{op_name} output zero points")
      raise Error, "old_zp_y=4 is ambiguous with #{op_name}'s fixed payload" if old_zp_y == 4
      patch_s_record_last_byte(reference, 14, 131, old_zp_y, new_zp_y, "#{op_name} zp_y")
    end

    def self.patch_add_output_zero_point(reference, old_zp_y, new_zp_y) = patch_elementwise_output_zero_point(reference, old_zp_y, new_zp_y, "Add")
    def self.patch_sub_output_zero_point(reference, old_zp_y, new_zp_y) = patch_elementwise_output_zero_point(reference, old_zp_y, new_zp_y, "Sub")

    # Gemm/MatMul zp_y (S record reg=120, tag=132). zp_y = 128 uses another form and is refused.
    def self.patch_matmul_gemm_output_zero_point(reference, old_zp_y, new_zp_y)
      zero_point_args!([old_zp_y, new_zp_y], "output zero points")
      raise Error, "Gemm/MatMul zp_y=128 uses a different form and cannot be patched in place" if old_zp_y == 128 || new_zp_y == 128
      patch_s_record_last_byte(reference, 120, 132, old_zp_y, new_zp_y, "Gemm/MatMul zp_y")
    end

    # Offsets of pattern, which must occur exactly count times on a stride grid.
    def self.mcode_strided_run(mc, pattern, stride, count = 4)
      hits = mcode_find_all(mc, pattern)
      if hits.size != count || hits.each_cons(2).any? { |a, b| b - a != stride }
        raise Error, "pattern #{pattern.unpack1("H*")} hits #{hits}: not a stride-#{stride} x#{count} run"
      end
      hits
    end

    def self.apply_edits(reference, edits)
      out = reference.b.dup
      edits.each { |off, pat| out[off, pat.bytesize] = pat }
      out
    end

    # Two-input Mul input side: site A (1/x), site C (z/(x*y)), site B (1/y; full stride 7 or short stride 6).
    def self.patch_mul_scales(reference, old_scales, new_scales)
      ox, oy, oz = old_scales.map(&:to_f)
      nx, ny, nz = new_scales.map(&:to_f)
      edits = []
      locate = lambda do |old_v, new_v, stride, width = 4|
        old_pat = f32_word(old_v).byteslice(0, width)
        new_pat = f32_word(new_v).byteslice(0, width)
        mcode_strided_run(reference, old_pat, stride).each { |off| edits << [off, new_pat] }
      end
      locate.call(1.0 / ox, 1.0 / nx, 8)
      locate.call(oz / (ox * oy), nz / (nx * ny), 8)
      begin
        locate.call(1.0 / oy, 1.0 / ny, 7)
      rescue Error
        locate.call(1.0 / oy, 1.0 / ny, 6, 3)
      end
      apply_edits(reference, edits)
    end

    # Mul's output quads: 03 <f32(z)> 81 <tag2>, x4 at stride 7.
    def self.patch_mul_output_quad(reference, old_z_scale, new_z_scale)
      mc = reference.b
      hits = mcode_strided_run(mc, f32_word(old_z_scale), 7)
      hits.each do |off|
        lead = mc.getbyte(off - 1)
        tag1 = mc.getbyte(off + 4)
        raise Error, format("quad @%d: frame %02x/%02x is not 03../81.", off, lead, tag1) if lead != 0x03 || tag1 != 0x81
      end
      apply_edits(mc, hits.map { |off| [off, f32_word(new_z_scale)] })
    end

    # Output quad for Gemm/Conv/MatMul (05 50 0f lead-in) and Mul (bare 03 frame).
    def self.patch_output_quad(reference, old_z_scale, new_z_scale)
      mc = reference.b
      hits = mcode_strided_run(mc, f32_word(old_z_scale), 7)
      lead_in = mc.byteslice([hits[0] - 3, 0].max, hits[0] - [hits[0] - 3, 0].max)
      if lead_in != "\x05\x50\x0F".b && mc.getbyte(hits[0] - 1) != 0x03
        raise Error, "quad @#{hits[0]}: lead-in #{lead_in.unpack1("H*")} is neither the generalized 05500f frame nor Mul's bare 03 frame"
      end
      hits.each do |off|
        raise Error, format("quad @%d: tail byte %02x is not 81", off, mc.getbyte(off + 4)) if mc.getbyte(off + 4) != 0x81
      end
      apply_edits(mc, hits.map { |off| [off, f32_word(new_z_scale)] })
    end

    # Site A: f32(1/x_scale) x4 at stride 8 (Gemm, Conv, MatMul's B operand).
    def self.patch_site_a(reference, old_x_scale, new_x_scale)
      hits = mcode_strided_run(reference, f32_word(1.0 / old_x_scale), 8)
      apply_edits(reference, hits.map { |off| [off, f32_word(1.0 / new_x_scale)] })
    end

    def self.patch_reshape_gather_scales(reference, old_x_scale, new_x_scale, old_z_scale, new_z_scale)
      words = {}
      { "old_x_scale" => old_x_scale, "old_z_scale" => old_z_scale, "new_x_scale" => new_x_scale,
        "new_z_scale" => new_z_scale }.each do |name, v|
        raise Error, "#{name} must be finite and positive: #{v}" unless v.to_f.finite? && v.to_f > 0.0
        words[name] = f32_word(v)
      end
      raise Error, "reference Reshape+Gather input/output scales must match" if words["old_x_scale"] != words["old_z_scale"]
      raise Error, "target Reshape+Gather input/output scales must match" if words["new_x_scale"] != words["new_z_scale"]
      patch_output_quad(patch_site_a(reference, old_x_scale, new_x_scale), old_z_scale, new_z_scale)
    end

    # MatMul A quad form: short (3-byte) exactly when f32(1/a)'s high byte is 0x42.
    def self.matmul_a_quad_form(a_scale) = f32_word(1.0 / a_scale).getbyte(3) == 0x42 ? "short" : "full"

    # MatMul's rank-3 A quad, within one form only (a form-crossing edit reflows the stream).
    def self.patch_matmul_a_scale(reference, old_a_scale, new_a_scale)
      old_form = matmul_a_quad_form(old_a_scale)
      new_form = matmul_a_quad_form(new_a_scale)
      if old_form != new_form
        raise Error, "cannot patch MatMul A's quad from #{old_a_scale} (#{old_form} form) to #{new_a_scale} " \
                     "(#{new_form} form): a form-crossing edit is not a local patch"
      end
      old_w = f32_word(1.0 / old_a_scale)
      new_w = f32_word(1.0 / new_a_scale)
      if old_form == "full"
        return apply_edits(reference, mcode_strided_run(reference, old_w, 7).map { |off| [off, new_w] })
      end
      hits = mcode_find_all(reference, old_w.byteslice(0, 3))
      hit_set = hits.to_h { |h| [h, true] }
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
      raise Error, "short-form A quad for #{old_a_scale} not found as a stride-6 x4 run" unless run.size == 4
      apply_edits(reference, run.map { |off| [off, new_w.byteslice(0, 3)] })
    end

    # x's zero point in the literal unit 02 10 1b <zp_x> 83 36 (Mul and Conv), only where it is present.
    def self.patch_mul_zp_x(reference, old_zp_x, new_zp_x)
      raise Error, "zp_x must be a uint8: old=#{old_zp_x} new=#{new_zp_x}" unless (0..255).cover?(old_zp_x) && (0..255).cover?(new_zp_x)
      hits = mcode_find_all(reference, [0x02, 0x10, 0x1B, old_zp_x, 0x83, 0x36].pack("C6"))
      raise Error, "literal zp_x unit for #{old_zp_x} not found exactly once (found #{hits.size})" unless hits.size == 1
      out = reference.b.dup
      out.setbyte(hits[0] + 3, new_zp_x)
      out
    end

    def self.patch_conv_zp_x(reference, old_zp_x, new_zp_x) = patch_mul_zp_x(reference, old_zp_x, new_zp_x)

    # Gemm bank 0x81 field 192's operand: 4c 05 <1024 / K - 1> (understood, not generatable).
    def self.bank81_field192_operand(k) = [0x4C, 0x05, 1024 / k - 1].pack("C3")

    REG8_QUAD_CANDIDATES = ["\x33\x00\x20", "\x23\x00\x40", "\x23\x00\x30", "\x23\x00\x10"].map(&:b).freeze
    REG8_QUAD_ANCHOR = "\xA2\x00\x00\x00\x12\x00\x00\x00".b.freeze

    # MatMul's 4-slot reg=8 pool, rewritten to a permutation of its 4 candidates.
    def self.emit_matmul_reg8_quad(reference, permutation)
      perm = permutation.map(&:b)
      unless perm.size == 4 && perm.sort == REG8_QUAD_CANDIDATES.sort
        raise Error, "permutation must contain each reg=8 candidate exactly once"
      end
      hits = mcode_find_all(reference, REG8_QUAD_ANCHOR)
      raise Error, "reg=8 quad anchor found #{hits.size} times in reference_mcode, expected exactly 1" unless hits.size == 1
      anchor = hits[0]
      out = reference.b.dup
      [anchor + 8, anchor + 16, anchor + 24].zip(perm.first(3)).each { |off, c| out[off + 4, 3] = c }
      out[anchor + 33 + 1, 3] = perm[3]
      out
    end

    CONV_REG8_ANCHOR = [0x00, 0x12, 132, 170].pack("C4").freeze
    CONV_REG8_CLASSES = { "P1" => "\x23\x00\x20".b, "P2" => "\x23\x00\x10".b, "P3" => "\x23\x00\x40".b, "P4" => "\x30".b }.freeze

    def self.conv_reg8_slot_bytes(cls, tag, reg)
      payload = CONV_REG8_CLASSES.fetch(cls)
      [payload.bytesize - 1].pack("C") + payload + [tag, reg].pack("C2")
    end

    # Conv's 3-of-4 reg=8 pool (anchored at reg=170): slot1 = [class, tag], slot2/3 = [reg, class, tag].
    # Length-changing; the tail-vector header word is retargeted.
    def self.emit_conv_reg8_group(reference, slot1, slot2, slot3)
      s1_class, s1_tag = slot1
      raise Error, "slot1 class must be one of #{CONV_REG8_CLASSES.keys.sort}, got #{s1_class}" unless CONV_REG8_CLASSES.key?(s1_class)
      [slot2, slot3].each do |reg, cls, tag|
        raise Error, "slot class must be one of #{CONV_REG8_CLASSES.keys.sort}, got #{cls}" unless CONV_REG8_CLASSES.key?(cls)
        raise Error, "slot register must be one of 8/242/176, got #{reg}" unless [8, 242, 176].include?(reg)
        raise Error, "slot tag must be 130 or 132, got #{tag}" unless [130, 132].include?(tag)
      end
      raise Error, "the 3 slots must use 3 DISTINCT classes" unless [s1_class, slot2[1], slot3[1]].uniq.size == 3
      raise Error, "slot1 tag must be 130 or 132, got #{s1_tag}" unless [130, 132].include?(s1_tag)
      mc = reference.b
      hits = mcode_find_all(mc, CONV_REG8_ANCHOR)
      raise Error, "reg=170 anchor found #{hits.size} times in reference_mcode, expected exactly 1" unless hits.size == 1
      anchor = hits[0]
      reg172_tag = s1_class == "P4" ? 134 : 132
      group = mc.byteslice(anchor, 4) + [0x00, 0x22, reg172_tag, 172].pack("C4") +
              conv_reg8_slot_bytes(s1_class, s1_tag, 174) +
              conv_reg8_slot_bytes(slot2[1], slot2[2], slot2[0]) + conv_reg8_slot_bytes(slot3[1], slot3[2], slot3[0])
      pos = anchor + 8
      3.times { pos += mc.getbyte(pos) + 4 }
      edited = mc.byteslice(0, anchor) + group + mc.byteslice(pos, mc.bytesize - pos)
      retarget_tail_vector(mc, edited)
    end

    GEMM_REG8_CLASSES = ["\x93\x00\x40", "\x93\x00\x30", "\x23\x00\x20", "\x23"].map(&:b).freeze

    # [start, end) of Gemm's reg=78-anchored 3-slot reg=8 group.
    def self.gemm_reg8_group_bounds(reference)
      recs = mcode_decode(reference, **MCODE_FULL_RULE)
      anchors = recs.select do |r|
        r["kind"] == "S" && r["reg"] == 78 && [130, 132].include?(r["tag"]) && GEMM_REG8_CLASSES.include?(r["payload"])
      end
      raise Error, "reg=78 pool anchor found #{anchors.size} times, expected exactly 1" unless anchors.size == 1
      start = anchors[0]["at"]
      ends = recs.select { |r| r["kind"] == "V" && r["verb"] == 162 && r["field"].zero? && r["bank"].zero? && r["at"] > start }
      raise Error, "no verb=162,field=0,bank=0 V-record found after the reg=78 anchor" if ends.empty?
      [start, ends.map { |r| r["at"] }.min]
    end

    # Splices a donor build's compiled Gemm reg=8 group into the reference in place of its own.
    def self.emit_gemm_reg8_group(reference, donor)
      rs, re_ = gemm_reg8_group_bounds(reference)
      ds, de = gemm_reg8_group_bounds(donor)
      mc = reference.b
      edited = mc.byteslice(0, rs) + donor.b.byteslice(ds, de - ds) + mc.byteslice(re_, mc.bytesize - re_)
      retarget_tail_vector(mc, edited)
    end

    # After a length-changing edit, moves the header word that points at the tail vector by the length
    # delta. Leaves tail key 5 and alignment as they are (see tiny_emit.py's warning).
    def self.retarget_tail_vector(reference, edited)
      mc = reference.b
      t_ref = find_tail_vector(mc)
      idx = mc.index("\xA1\x00\x40\x02".b)
      first_verb = idx && idx.positive? ? idx : 297
      header_off = (0...(first_verb - 3)).step(4).find { |o| o + mc.byteslice(o, 4).unpack1("V") == t_ref }
      raise Error, "could not locate the tail-vector header word in reference_mcode" if header_off.nil?
      out = edited.b.dup
      out[header_off, 4] = [t_ref + edited.bytesize - mc.bytesize - header_off].pack("V")
      out
    end
  end
end
