#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hmx"

H = UopGen::HMX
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
  rescue H::Error
    raised = true
  end
  abort "FAIL: expected UopGen::HMX::Error (#{msg})" unless raised
end

# 1. HMX_IDX layout + fp16 conversion roundtrips
check(H.hmx_idx(0, 0) == 0 && H.hmx_idx(1, 0) == 1 && H.hmx_idx(0, 1) == 2 && H.hmx_idx(2, 0) == 64, "hmx_idx layout")
[0.0, 1.0, -1.0, 0.5, 65504.0, 2.5].each do |v|
  h = H.f64_to_fp16(v)
  check((H.fp16_to_f64(h) - v).abs < 1e-6, "fp16 roundtrip #{v}")
end

# 2. HMX fp16 32x32 WMMA reference (identity B, C=0 -> D == A)
a16 = Array.new(1024, 0)
b16 = Array.new(1024, 0)
c16 = Array.new(1024, 0)
32.times do |i|
  a16[H.hmx_idx(i, 0)] = H.f64_to_fp16((i + 1).to_f)
  b16[H.hmx_idx(i, i)] = 0x3c00 # 1.0
end
d16 = H.hmx_fp16_wmma_ref(a16, b16, c16)
32.times { |i| check((H.fp16_to_f64(d16[H.hmx_idx(i, 0)]) - (i + 1)).abs < 1e-3, "fp16 wmma identity row #{i}") }
check_raises("bad fp16 tile size") { H.hmx_fp16_wmma_ref([0], b16, c16) }

# 3. HMX int8 64x32 WMMA reference
a8 = Array.new(2048, 0)
b8 = Array.new(1024, 0)
c8 = Array.new(2048, 0)
32.times do |k|
  a8[k] = 2 # row 0 all 2s
  b8[128 * (k / 4) + 4 * 0 + (k % 4)] = 3 # col 0 all 3s
end
c8[0] = 10
d8 = H.hmx_i8_wmma_ref(a8, b8, c8)
check(d8[0] == 10 + 32 * 2 * 3, "i8 wmma dot product")
check_raises("bad i8 tile size") { H.hmx_i8_wmma_ref([0], b8, c8) }

# 4. C emission structure checks (HMX_REF + hardware mxmem + qfloat)
f16_c = H.emit_hmx_fp16_wmma_c(name: "hmx_f16", vt: "vhf1024")
check(f16_c.include?("activation.hf = mxmem") && f16_c.include?("after.hf = acc"), "fp16 hardware asm")
check(f16_c.include?("__hmx_h2d") && f16_c.include?("HMX_IDX"), "fp16 HMX_REF")

i8_c = H.emit_hmx_i8_wmma_c(name: "hmx_i8", vt_a: "vu8_2048", vt_b: "vi8_1024", vt_c: "vi32_2048")
check(i8_c.include?("activation.ub = mxmem") && i8_c.include?("after:retain:cm.ub = acc"), "i8 hardware asm")

qf_mul = H.emit_qfloat_mul_helpers([32, 64])
check(qf_mul.any? { |l| l.include?("__hvx_mulsf") } && qf_mul.any? { |l| l.include?("__hvx_mul_f64") }, "qfloat mul helpers")
check_raises("bad qfloat width") { H.emit_qfloat_mul_helpers([16]) }

qf_math = H.emit_qfloat_math_helpers([[:exp2, 1], [:exp2, 32], [:recip, 1], [:sqrt, 1]])
check(qf_math.any? { |l| l.include?("#define __TG_EXP2") } && qf_math.any? { |l| l.include?("__tg_recip_s") }, "qfloat math helpers")

# 5. Compile & run HMX_REF + scalar qfloat math in C
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #define HMX_REF 1
    #include <stdio.h>
    #include <math.h>
    typedef unsigned short vhf1024 __attribute__((vector_size(2048)));
    typedef unsigned char vu8_2048 __attribute__((vector_size(2048)));
    typedef signed char vi8_1024 __attribute__((vector_size(1024)));
    typedef int vi32_2048 __attribute__((vector_size(8192)));
    #{f16_c}
    #{i8_c}
    #{qf_math.reject { |l| l.include?("__hvx_") || l.include?("__tg_exp2_v") || l.include?("__tg_recip_v") || l.include?("__tg_sqrt_v") || l.include?("__tg_exp2_f32") || l.include?("#define __TG_EXP2") }.join("\n")}
    int main(void) {
      vhf1024 a = {0}, b = {0}, c = {0};
      a[HMX_IDX(0, 0)] = 0x4000; /* 2.0 */
      b[HMX_IDX(0, 0)] = 0x4200; /* 3.0 */
      vhf1024 d = __hmx_f16(a, b, c);
      if (fabs(__hmx_h2d(d[HMX_IDX(0, 0)]) - 6.0) > 1e-3) return 1;
      vu8_2048 ua = {0}; vi8_1024 ib = {0}; vi32_2048 ic = {0};
      ua[0] = 4; ib[0] = -5; ic[0] = 30;
      vi32_2048 id = __hmx_i8(ua, ib, ic);
      if (id[0] != 10) return 2;
      if (fabsf(__tg_exp2_s(3.0f) - 8.0f) > 1e-4f) return 3;
      if (fabsf(__tg_recip_s(4.0f) - 0.25f) > 1e-4f) return 4;
      if (fabsf(__tg_sqrt_s(9.0f) - 3.0f) > 1e-4f) return 5;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "hmx_ref_test.c")
    bin = File.join(dir, "hmx_ref_test")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", "-Wno-psabi", src, "-lm", "-o", bin)
    check(st.success?, "C compile HMX_REF: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run HMX_REF: #{err2}")
  end
end

puts "tests/uop/hmx/test_hmx.rb: #{$checks} checks passed"
