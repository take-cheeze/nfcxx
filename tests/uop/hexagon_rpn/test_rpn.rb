#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hexagon_rpn"

R = UopGen::HexagonRPN
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Monotone float key & TopK tie-order
check(R.tk_key(-1.0) < R.tk_key(-0.0) && R.tk_key(-0.0) == R.tk_key(0.0) && R.tk_key(0.0) < R.tk_key(1.0), "tk_key monotone")
tk = R.topk_ref([0.5, 1.0, 0.5, -2.0, 1.0], 3)
check(tk[:indices] == [1, 4, 0] && tk[:values] == [1.0, 1.0, 0.5], "topk_ref tie order")

# 2. PD LUT & u8 RoiAlign requant params
lut = R.pd_build_lut(bb_s: 0.02, bb_z: 128, s1: 0.02, z1: 128, s2: 0.02, z2: 128)
check(lut.size == 256 && lut[128] == 0.0 && (lut[129] - 0.02).abs < 1e-6, "pd_build_lut identity")

rq = R.ru8_requant_params(0.02, 0.05, 4)
check(rq[:mult] > 0 && rq[:shift] > 0, "ru8_requant_params positive")

# 3. Compile & cross-check all 3 C headers against Ruby
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #include <math.h>
    #include <stdio.h>
    #{R.emit_topk_primitives_h}
    #{R.emit_pd_primitives_h}
    #{R.emit_roialign_u8_primitives_h}
    int main(void) {
      float vals[5] = {0.5f, 1.0f, 0.5f, -2.0f, 1.0f};
      uint32_t a[5], b[5], ta[5], tb[5];
      for (int i = 0; i < 5; i++) { a[i] = tk_key(vals[i]); b[i] = (uint32_t)i; }
      int w = tk_radix_desc(a, b, ta, tb, 5);
      uint32_t* idx = w ? tb : b;
      if (idx[0] != 1 || idx[1] != 4 || idx[2] != 0) return 1;
      if (fabsf(pd_expf(1.0f) - 2.7182818f) > 1e-5f) return 2;
      if (pd_qdq_fast(0.06f, 0.02f, 50.0f, 128) != pd_qdq(0.06f, 0.02f, 128)) return 3;
      int32_t mult = 0, shift = 0;
      ru8_requant_params(0.02f, 0.05f, 4, &mult, &shift);
      if (mult != #{rq[:mult]} || shift != #{rq[:shift]}) return 4;
      ru8_axis_t ay, ax;
      ru8_axis(1.25f, 4, &ay);
      ru8_axis(0.75f, 4, &ax);
      int32_t wt[4];
      ru8_weights(&ay, &ax, wt);
      if (wt[0] + wt[1] + wt[2] + wt[3] != RU8_ONE) return 5;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "rpn_test.c")
    bin = File.join(dir, "rpn_test")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", "-ffp-contract=off", src, "-o", bin)
    check(st.success?, "C compile hexagon_rpn: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run hexagon_rpn: #{err2}")
  end
end

puts "tests/uop/hexagon_rpn/test_rpn.rb: #{$checks} checks passed"
