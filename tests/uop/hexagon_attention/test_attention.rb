#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hexagon_attention"

HA = UopGen::HexagonAttention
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
  rescue HA::Error
    raised = true
  end
  abort "FAIL: expected UopGen::HexagonAttention::Error (#{msg})" unless raised
end

# 1. MSDA shape pack/unpack/buffer counts + refusals
desc = {
  nv: 6, l: 4, s: 256 + 64 + 16 + 4, m: 8, d: 32, p: 4, q: 100, no: 1,
  mode: HA::MSDA_REF_BOX, nvr: 6, rl: 4, r: 1, rd: 4, has_vis: true, vdtype: HA::MSDA_U8,
  h: [16, 8, 4, 2], w: [16, 8, 4, 2], start: [0, 256, 320, 336]
}
packed = HA.msda_shape_pack(desc)
check(packed.size == HA::MSDA_SHAPE_HDR + 3 * 4, "msda_shape_pack len")
unpacked = HA.msda_shape_unpack(packed)
check(unpacked == desc, "msda_shape_unpack roundtrip")

cnt = HA.msda_buffer_counts(desc)
check(cnt[:value] == 6 * 340 * 8 * 32 && cnt[:out] == 100 * 8 * 32 && cnt[:vis] == 600, "msda_buffer_counts")
check_raises("box ref requires RD=4") { HA.msda_check(desc.merge(rd: 2)) }
check_raises("level exceeds S") { HA.msda_check(desc.merge(s: 100)) }

# 2. MCC HVX header check
mb_h = HA.emit_mb_hvx_primitives_h
check(mb_h.include?("mbv_lanesum") && mb_h.include?("mbv_srecip") && mb_h.include?("Q6_Wqf32_vmpy_VhfVhf"), "mb_hvx header")

# 3. C compile & runtime cross-check of msda_shape.h
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #include <stdio.h>
    #{HA.emit_msda_shape_h}
    #{mb_h}
    int main(void) {
      int32_t raw[#{packed.size}] = { #{packed.join(', ')} };
      msda_args_t a;
      int hv = msda_shape_unpack(raw, #{packed.size}, &a);
      if (hv != 1 || msda_check(&a) != 0) return 1;
      int32_t out[#{packed.size}];
      int len = msda_shape_pack(&a, out);
      if (len != #{packed.size}) return 2;
      for (int i = 0; i < len; i++) if (out[i] != raw[i]) return 3;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "attn_test.c")
    bin = File.join(dir, "attn_test")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", src, "-o", bin)
    check(st.success?, "C compile hexagon_attention: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run hexagon_attention: #{err2}")
  end
end

puts "tests/uop/hexagon_attention/test_attention.rb: #{$checks} checks passed"
