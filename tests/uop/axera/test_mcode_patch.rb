#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/axera_mcode_patch"

P = UopGen::AxeraMCodePatch
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def check_raises(msg)
  $checks += 1
  raised = false
  begin
    yield
  rescue P::Error
    raised = true
  end
  abort "FAIL: expected UopGen::AxeraMCodePatch::Error (#{msg})" unless raised
end

# 1. minmax_scale & emit_neg
check((P.minmax_scale([[-1.0, 0.0], [1.55]]) - 2.55 / 255.0).abs < 1e-12, "minmax_scale")
check_raises("empty samples") { P.minmax_scale([[]]) }

neg_ref = "\x00\x01".b + [0.02].pack("e") + "\x99\xaa\xbb".b + [0.02].pack("e") + "\xff".b
neg_out = P.emit_neg(neg_ref, 0.02, 0.05)
check(P.find_scale_words(neg_out, 0.05) == [2, 9], "emit_neg patches all copies")
check_raises("missing neg scale") { P.emit_neg(neg_ref, 0.99, 0.05) }

# 2. patch_mul_scales (full form + short form site B)
ox, oy, oz = 0.02, 0.04, 0.01
nx, ny, nz = 0.05, 0.08, 0.02
site_a = (0...4).map { [1.0 / ox].pack("e") + "\xa1\x00\x10\x00".b }.join
site_c = (0...4).map { [oz / (ox * oy)].pack("e") + "\xa1\x00\x20\x00".b }.join
site_b_full = (0...4).map { [1.0 / oy].pack("e") + "\x81\x82\x03".b }.join
mul_ref = "\xde\xad".b + site_a + "\xbe\xef".b + site_c + "\xca\xfe".b + site_b_full
mul_out = P.patch_mul_scales(mul_ref, [ox, oy, oz], [nx, ny, nz])
check(P.find_scale_words(mul_out, 1.0 / nx).size == 4, "patch_mul_scales site A")
check(P.find_scale_words(mul_out, nz / (nx * ny)).size == 4, "patch_mul_scales site C")
check(P.find_scale_words(mul_out, 1.0 / ny).size == 4, "patch_mul_scales site B full")

site_b_short = (0...4).map { [1.0 / oy].pack("e").byteslice(0, 3) + "\x82\x01\x02".b }.join
mul_short = "\xde\xad".b + site_a + "\xbe\xef".b + site_c + "\xca\xfe".b + site_b_short
mul_short_out = P.patch_mul_scales(mul_short, [ox, oy, oz], [nx, ny, nz])
check(P.find_all(mul_short_out, [1.0 / ny].pack("e").byteslice(0, 3)).size == 4, "patch_mul_scales site B short")

# 3. patch_mul_output_quad & patch_output_quad & patch_reshape_gather_scales
mul_q = "\x00\x00".b + (0...4).map { "\x03".b + [0.02].pack("e") + "\x81\x80".b }.join
mul_q_out = P.patch_mul_output_quad(mul_q, 0.02, 0.05)
check(P.find_scale_words(mul_q_out, 0.05) == [3, 10, 17, 24], "patch_mul_output_quad")

gen_q = "\x05\x50\x0f".b + (0...4).map { [0.02].pack("e") + "\x81\x82\x03".b }.join
gen_q_out = P.patch_output_quad(gen_q, 0.02, 0.05)
check(P.find_scale_words(gen_q_out, 0.05) == [3, 10, 17, 24], "patch_output_quad 05500f")

rg_ref = site_a + "\x00".b + gen_q
rg_out = P.patch_reshape_gather_scales(rg_ref, 0.02, 0.05, 0.02, 0.05)
check(P.find_scale_words(rg_out, 1.0 / 0.05).size == 4 && P.find_scale_words(rg_out, 0.05).size == 4, "patch_reshape_gather_scales")
check_raises("mismatched reshape+gather scales") { P.patch_reshape_gather_scales(rg_ref, 0.02, 0.05, 0.03, 0.05) }

# 4. matmul_a_quad_form & patch_matmul_a_scale
check(P.matmul_a_quad_form(0.02) == "short", "1/0.02 = 50 -> 0x42 short")
check(P.matmul_a_quad_form(0.005) == "full", "1/0.005 = 200 -> 0x43 full")
check_raises("form crossing") { P.patch_matmul_a_scale("\x00".b * 32, 0.02, 0.005) }

mm_short = "\x00".b + (0...4).map { [1.0 / 0.02].pack("e").byteslice(0, 3) + "\x82\x01\x02".b }.join
mm_short_out = P.patch_matmul_a_scale(mm_short, 0.02, 0.01) # 1/0.01 = 100 -> 0x42 short
check(P.find_all(mm_short_out, [1.0 / 0.01].pack("e").byteslice(0, 3)).size == 4, "patch_matmul_a_scale short")

# 5. patch_mul_zp_x / patch_conv_zp_x / bank81_field192_operand / emit_matmul_reg8_quad
zp_ref = "\x11\x22\x02\x10\x1b\x80\x83\x36\x44".b
zp_out = P.patch_conv_zp_x(zp_ref, 128, 64)
check(zp_out.getbyte(5) == 64, "patch_conv_zp_x")
check_raises("zp_x missing") { P.patch_mul_zp_x(zp_ref, 99, 64) }

check(P.bank81_field192_operand(256) == "\x4c\x05\x03".b, "bank81_field192_operand K=256")
check(P.bank81_field192_operand(512) == "\x4c\x05\x01".b, "bank81_field192_operand K=512")

orig_perm = P::REG8_QUAD_CANDIDATES
rev_perm = orig_perm.reverse
reg8_ref = "\xaa".b + P::REG8_QUAD_ANCHOR +
           "\xa1\x00\x00\x00".b + orig_perm[0] + "\x00".b +
           "\xa1\x00\x00\x00".b + orig_perm[1] + "\x00".b +
           "\xa1\x00\x00\x00".b + orig_perm[2] + "\x82".b +
           "\x00\x02".b + orig_perm[3] + "\x80\x08".b
reg8_out = P.emit_matmul_reg8_quad(reg8_ref, rev_perm)
check(reg8_out.byteslice(1 + 8 + 4, 3) == rev_perm[0] && reg8_out.byteslice(1 + 33 + 1, 3) == rev_perm[3], "emit_matmul_reg8_quad")
check_raises("bad reg8 perm") { P.emit_matmul_reg8_quad(reg8_ref, [orig_perm[0]] * 4) }

puts "tests/uop/axera/test_mcode_patch.rb: #{$checks} checks passed"
