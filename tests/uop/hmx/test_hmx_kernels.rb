#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hmx_kernels"

HK = UopGen::HMXKernels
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
  rescue HK::Error
    raised = true
  end
  abort "FAIL: expected UopGen::HMXKernels::Error (#{msg})" unless raised
end

# 1. Header emitters
blk_h = HK.emit_hmx_block_h
check(blk_h.include?("hmx_blk_mac_f16") && blk_h.include?("hmx_blk_mac_u8cm_deep") && blk_h.include?("after:cm:sat.ub = acc"), "hmx_block.h")
rt_h = HK.emit_hmx_runtime_h
check(rt_h.include?("HAP_power_set_HMX") && rt_h.include?("HAP_compute_res_hmx_lock"), "hmx_runtime.h")

# 2. Ruby pack_w_u8cm and gemm_u8_vtcm_layout
lay = HK.gemm_u8_vtcm_layout(128, 64, 128, resident_w: false)
check(lay[:a_off] == 0 && lay[:w_off] == [8192, 24_576] && lay[:c_off] == 40_960 && lay[:t_off] == 49_152 && lay[:total_bytes] == 50_176, "gemm_u8_vtcm_layout streaming")
check(lay[:a_span_fits_256kb], "fits 256KB VTCM window")

lay_res = HK.gemm_u8_vtcm_layout(64, 64, 128, resident_w: true)
check(lay_res[:w_off] == [4096, 12_288] && lay_res[:total_bytes] == 4096 + 8192 + 8192 + 1024, "gemm_u8_vtcm_layout resident")
check_raises("bad K") { HK.gemm_u8_vtcm_layout(64, 16, 64) }
check_raises("bad N") { HK.gemm_u8_vtcm_layout(64, 32, 32) }

w = (0...(32 * 64)).map { |i| ((i * 7 + 3) % 251) - 125 }
packed_rb = HK.pack_w_u8cm(w, 32, 64)
check(packed_rb.size == 32 * 64, "pack_w_u8cm size")

# 3. Cross-check Ruby vs compiled C hmx_pack_w_u8cm + hmx_gemm_u8_layout
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #{HK.emit_hmx_block_h}
    #{HK.emit_gemm_u8_helpers_c}
    #include <stdio.h>
    int main(void) {
      size_t ao, wo[2], co, to;
      size_t tot = hmx_gemm_u8_layout(128, 64, 128, 0, &ao, wo, &co, &to);
      if (ao != 0 || wo[0] != 8192 || wo[1] != 24576 || co != 40960 || to != 49152 || tot != 50176) return 1;
      int8_t W[32 * 64], out[32 * 64];
      for (int i = 0; i < 32 * 64; i++) W[i] = (int8_t)(((i * 7 + 3) % 251) - 125);
      hmx_pack_w_u8cm(W, 32, 64, out);
      static const int8_t want[8] = { #{packed_rb[0, 8].join(', ')} };
      for (int i = 0; i < 8; i++) if (out[i] != want[i]) return 2;
      static const int8_t want_tail[8] = { #{packed_rb[-8, 8].join(', ')} };
      for (int i = 0; i < 8; i++) if (out[32 * 64 - 8 + i] != want_tail[i]) return 3;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "hmx_k.c")
    bin = File.join(dir, "hmx_k")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", src, "-o", bin)
    check(st.success?, "C compile hmx_kernels: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run hmx_kernels: #{err2}")
  end
end

puts "tests/uop/hmx/test_hmx_kernels.rb: #{$checks} checks passed"
