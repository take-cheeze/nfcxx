#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/hmx_qconv"

QC = UopGen::HMXQConv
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
  rescue QC::Error
    raised = true
  end
  abort "FAIL: expected UopGen::HMXQConv::Error (#{msg})" unless raised
end

# 1. qc_geom + qc_flat_pack/unpack roundtrip
g = QC.qc_geom(14, 14, pad_h: 1, pad_w: 1)
check(g[:wp] == 16 && g[:m0] == 48 && g[:oblk] == 1 && (g[:m0] + g[:p] * g[:wp]) % 64 == 0, "qc_geom 14x14")
check(QC.qc_geom_pix(g, 0, 0) == 64 && QC.qc_geom_bytes(g, 2) == g[:nblk] * 2 * 2048, "qc_geom_pix & bytes")

x = (0...(4 * 5 * 32)).map { |i| (i * 13 + 7) & 0xff }
g_small = QC.qc_geom(4, 5, pad_h: 1, pad_w: 1)
packed = QC.qc_flat_pack(x, 4, 5, 32, 128, g_small)
check(packed[0] == 128, "padding filled with zx")
unpacked = QC.qc_flat_unpack(packed, g_small, 32)
check(unpacked == x, "qc_flat_pack / unpack roundtrip")

# 2. qc_pack_wk (3x3 with C=3 padded to Cp=32, N=64)
w3 = (0...(64 * 3 * 9)).map { |i| ((i * 5 + 1) % 21) - 10 }
res3 = QC.qc_pack_wk(w3, 64, 3, 3)
check(res3[:cp] == 32 && res3[:wk].size == 9 * 32 * 64 && res3[:wp].size == 9 * 2048, "qc_pack_wk 3x3 sizes")
check_raises("bad N") { QC.qc_pack_wk(w3, 32, 3, 3) }
check_raises("even k") { QC.qc_pack_wk(w3, 64, 3, 2) }

# 3. qc_pack_params (QC_FAST + QC_EXACT constants + dead-column handling)
k = 32
n = 32
w_km = Array.new(k * n) { |i| ((i * 11 + 3) % 15) - 7 }
# Make column 31 all zeros with bq=0 to exercise near-dead column branch
k.times { |kk| w_km[kk * n + 31] = 0 }
bq = Array.new(n) { |c| c == 31 ? 0 : (c * 17 - 100) }
sw = Array.new(n, 0.01)
p_res = QC.qc_pack_params(w_km, k, n, bq, zx: 128, sx: 0.02, sw: sw, sy: 0.05, zy: 120, relu: true)
check(p_res[:hdr] == { zy: 120, lo: 120, relu: 1, n: 32 }, "qc_pack_params header")
blk = p_res[:blocks][0]
check((blk[:tbl_fast][0] & (1 << 22)) != 0, "QC_FAST +0.5 bit set")
check(blk[:tbl_plane].map { |row| row[0] } == QC::PLANE_SCALES, "QC_EXACT plane scales")
check(blk[:F][0].between?(1, 21) && blk[:bm][0] > 0 && blk[:win][0] >= 3, "QC_EXACT active col constants")
check(blk[:L][31] == 0 && blk[:bm][31] == 0 && blk[:F][31] == 1 && blk[:win][31] == 0, "QC_EXACT dead col")

puts "tests/uop/hmx/test_hmx_qconv.rb: #{$checks} checks passed"
