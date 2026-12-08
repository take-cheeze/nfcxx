#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hmx_acc"

HA = UopGen::HMXAcc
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
  abort "FAIL: expected UopGen::HMXAcc::Error (#{msg})" unless raised
end

# 1. VTCM tile-cache geometry & window-safe panel strides
l256 = HA.vtcm_layout(vtcm_kb: 256)
check(l256 == { vtcm_kb: 256, ao: 16_384, ca: 76, cb: 40 }, "256KB VTCM layout")

l1024 = HA.vtcm_layout(vtcm_kb: 1024)
check(l1024 == { vtcm_kb: 1024, ao: 65_536, ca: 256, cb: 128 }, "1024KB VTCM layout")
check_raises("invalid vtcm_kb") { HA.vtcm_layout(vtcm_kb: 128) }

check(HA.panel_stride(6, vtcm_kb: 256) == 6, "256KB dense panel stride")
check(HA.panel_stride(6, vtcm_kb: 1024) == 8 && HA.panel_stride(33, vtcm_kb: 1024) == 64, "1024KB window-safe panel stride")

plan = HA.plan_panel_cache(m_tiles: 4, n_tiles: 8, k_tiles: 4, vtcm_kb: 256)
check(plan[:a_resident] && plan[:b_resident] && plan[:a_slots_used] == 16 && plan[:b_slots_used] == 32, "plan_panel_cache fits")

# 2. Compile & run HMX_REF accumulator-resident multi-K GEMM
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #define HMX_REF 1
    #include <math.h>
    #include <stdio.h>
    #{HA.emit_acc_helpers_c(vtcm_kb: 256)}
    int main(void) {
      unsigned short* a = __hmx_ca(0);
      unsigned short* b = __hmx_cb(0);
      for (int i = 0; i < 2048; i++) { a[i] = 0; b[i] = 0; }
      /* K = 2 tiles: tile 0 has 2.0 * 3.0 = 6.0, tile 1 has 1.5 * 4.0 = 6.0 -> sum = 12.0 */
      a[HMX_IDX(0, 0)] = 0x4000; b[HMX_IDX(0, 0)] = 0x4200;
      a[1024 + HMX_IDX(0, 0)] = 0x3e00; b[1024 + HMX_IDX(0, 0)] = 0x4400;
      __hmx_begin();
      __hmx_mac_span(a, b, 2);
      unsigned short* o = __hmx_store();
      if (fabs(__hmx_h2d(o[HMX_IDX(0, 0)]) - 12.0) > 1e-3) return 1;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "hmx_acc_test.c")
    bin = File.join(dir, "hmx_acc_test")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", src, "-lm", "-o", bin)
    check(st.success?, "C compile hmx_acc: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run hmx_acc: #{err2}")
  end
end

puts "tests/uop/hmx/test_hmx_acc.rb: #{$checks} checks passed"
