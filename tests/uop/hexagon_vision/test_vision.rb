#!/usr/bin/env ruby
# frozen_string_literal: true
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hexagon_vision"

V = UopGen::HexagonVision
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Ruby reference checks
tr = V.transpose_chw_hwc_ref([1, 2, 3, 4, 5, 6], 2, 3)
check(tr == [1, 4, 2, 5, 3, 6], "transpose_chw_hwc_ref")

boxes = [
  [0.0, 0.0, 10.0, 10.0],
  [1.0, 1.0, 10.0, 10.0], # high IoU with box 0
  [20.0, 20.0, 30.0, 30.0],
  [20.0, 20.0, 30.0, 30.0] # exact duplicate, same score -> lower index wins
]
scores = [0.9, 0.85, 0.8, 0.8]
kept = V.nms_ref(boxes, scores, iou_threshold: 0.5, max_out: 10)
check(kept == [0, 2], "nms_ref suppresses overlapping & duplicate boxes")

# 2. Header content checks
lh = V.emit_layout_transpose_h
rh = V.emit_roialign_h
nh = V.emit_nms_h
check(lh.include?("transpose_chw_hwc_hvx") && lh.include?("Q6_W_vshuff_VVR"), "layout header")
check(rh.include?("roialign_hwc") && rh.include?("roi_l2fetch"), "roialign header")
check(nh.include?("nms_scalar") && nh.include?("NMS_K1M"), "nms header")

# 3. Compile and run all three headers in C against Ruby references
cc = ENV["CC"] || %w[clang gcc cc].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if cc
  c_src = <<~C
    #include <math.h>
    #include <stdio.h>
    #{lh}
    #{rh}
    #{nh}
    int main(void) {
      float in_tr[6] = {1, 2, 3, 4, 5, 6}, out_tr[6] = {0};
      transpose_chw_hwc_scalar(in_tr, out_tr, 2, 3, 0, 3);
      float want_tr[6] = {1, 4, 2, 5, 3, 6};
      for (int i = 0; i < 6; i++) if (out_tr[i] != want_tr[i]) return 1;

      float feat[4 * 32] __attribute__((aligned(128)));
      for (int i = 0; i < 4 * 32; i++) feat[i] = 2.0f;
      float rois[4] = {0.0f, 0.0f, 2.0f, 2.0f};
      float roi_out[32] __attribute__((aligned(128))) = {0};
      roialign_hwc(feat, 2, 2, 32, rois, 1, 1, 1, 2, 1.0f, roi_out);
      for (int c = 0; c < 32; c++) if (fabsf(roi_out[c] - 2.0f) > 1e-5f) return 2;

      float b[16] = {
        0.0f, 0.0f, 10.0f, 10.0f,
        1.0f, 1.0f, 10.0f, 10.0f,
        20.0f, 20.0f, 30.0f, 30.0f,
        20.0f, 20.0f, 30.0f, 30.0f
      };
      float sc[4] = {0.9f, 0.85f, 0.8f, 0.8f};
      int sel[4], ord[4], tmp[4];
      int ns = nms_scalar(b, sc, 4, 0.5f, 10, sel, ord, tmp);
      if (ns != 2 || sel[0] != 0 || sel[1] != 2) return 3;
      return 0;
    }
  C
  Dir.mktmpdir do |dir|
    src = File.join(dir, "vision_test.c")
    bin = File.join(dir, "vision_test")
    File.write(src, c_src)
    _, err, st = Open3.capture3(cc, "-O1", "-Wall", "-Werror", "-Wno-psabi", "-ffp-contract=off", src, "-o", bin)
    check(st.success?, "C compile hexagon_vision: #{err}")
    _, err2, st2 = Open3.capture3(bin)
    check(st2.success?, "C run hexagon_vision: #{err2}")
  end
end

puts "tests/uop/hexagon_vision/test_vision.rb: #{$checks} checks passed"
