# frozen_string_literal: true
# The kernels' constant pools: weights in the order the IMC loads them, then the values the DPU streams or keeps.
module Constants
  module_function

  OUT_SCALE = 2.0**-12 # of every GEMM's fp16 output
  SPLIT = 254.0 # a value's lo part is in 1 / 254 of its hi part's step
  ROUND = 1536.0 # v + 1536 - 1536 rounds v to an integer in float18 (10-bit mantissa)
  EPS = 1e-6

  def f32(v) = v.pack("e*")

  def single(x) = [x].pack("e").unpack1("e")

  # One value over a word's 64 lanes.
  def lanes(*values) = values.map { |v| f32([v]) * 64 }.join

  # Piecewise linear functions for the DPU's lookup: 16 bins' upper ends, slopes, offsets (y = slope x + offset). A chain's
  # tables add up, each zero outside its own range. The numbers are the fits of the SDK's model_axscript/llm/luts.py,
  # generate_lut_table("inv_sqrt", 1e-8, 1e8, 3) and ("silu", -6, 6, 2).
  RSQRT = [
    [[2.2278982e-08, 4.962203e-08, 1.1053635e-07, 2.46102e-07, 5.48549e-07, 1.2218952e-06, 2.7213246e-06, 6.0610473e-06,
      1.3500452e-05, 3.0085444e-05, 6.699562e-05, 0.00014925003, 0.0003323555, 0.0007405281, 0.0016498566, 0.0036754608],
     [-2.6883811e+11, -8.086618e+10, -2.4326963e+10, -7.314866e+09, -2.1999124e+09, -6.6165146e+08, -1.9909837e+08, -5.9867136e+07,
      -1.8006016e+07, -5.419008e+06, -1.629184e+06, -490240.0, -147456.0, -44352.0, -13336.0, -4012.0],
     [12448.0, 8344.0, 5588.0, 3744.0, 2508.0, 1681.0, 1126.0, 754.5, 505.75, 338.75, 227.0, 152.125, 101.875, 68.25, 45.75,
      30.65625]],
    [[0.0036754608, 0.00818634, 0.018234253, 0.040618896, 0.0904541, 0.20153809, 0.4489746, 1.0, 2.2285156, 4.9609375, 11.0546875,
      24.625, 54.84375, 122.1875, 272.25, 606.0],
     [0.0, -1207.0, -363.0, -109.1875, -32.84375, -9.875, -2.9707031, -0.8935547, -0.26879883, -0.08087158, -0.02432251,
      -0.0073165894, -0.0022010803, -0.00066185, -0.00019907951, -5.9872866e-05],
     [0.0, 20.53125, 13.7578125, 9.21875, 6.1757812, 4.140625, 2.7734375, 1.8583984, 1.2451172, 0.8339844, 0.55908203, 0.37451172,
      0.25097656, 0.16809082, 0.11260986, 0.07543945]],
    [[606.0, 1350.0, 3008.0, 6700.0, 14928.0, 33248.0, 74048.0, 164992.0, 367360.0, 818688.0, 1.823744e+06, 4.061184e+06,
      9.043968e+06, 2.015232e+07, 4.489216e+07, 1.8437737e+19],
     [0.0, -1.8015504e-05, -5.416572e-06, -1.6298145e-06, -4.9034134e-07, -1.473818e-07, -4.4354238e-08, -1.333683e-08,
      -4.0126906e-09, -1.2068995e-09, -3.6288839e-10, -1.0919621e-10, -3.2827074e-11, -9.876544e-12, -2.971845e-12, 0.0],
     [0.0, 0.050567627, 0.03387451, 0.022705078, 0.015205383, 0.010192871, 0.006828308, 0.004573822, 0.0030651093, 0.0020542145,
      0.001376152, 0.0009217262, 0.0006175041, 0.00041389465, 0.0002772808, 9.648944e-05]]
  ].freeze
  SILU = [
    [[-5.6132812, -5.2265625, -4.8398438, -4.453125, -4.0664062, -3.6777344, -3.2910156, -2.9023438, -2.515625, -2.1289062,
      -1.7421875, -1.3544922, -0.96777344, -0.5805664, -0.19360352, 0.19360352],
     [0.0, -0.019546509, -0.02609253, -0.034423828, -0.04473877, -0.057006836, -0.070739746, -0.08465576, -0.09576416, -0.099243164,
      -0.08648682, -0.04626465, 0.030456543, 0.15112305, 0.31298828, 0.5],
     [0.0, -0.12988281, -0.1640625, -0.20422363, -0.25, -0.2998047, -0.35058594, -0.39624023, -0.42871094, -0.43774414, -0.4111328,
      -0.34228516, -0.23999023, -0.125, -0.032562256, 0.0030670166]],
    [[0.19360352, 0.5805664, 0.96777344, 1.3544922, 1.7421875, 2.1289062, 2.515625, 2.9023438, 3.2910156, 3.6777344, 4.0664062,
      4.453125, 4.8398438, 5.2265625, 5.6132812, 1.8437737e+19],
     [0.0, 0.6870117, 0.8486328, 0.96972656, 1.0458984, 1.0869141, 1.0996094, 1.0957031, 1.0849609, 1.0703125, 1.0566406, 1.0449219,
      1.0341797, 1.0263672, 1.0195312, 1.0146484],
     [0.0, -0.032562256, -0.125, -0.23999023, -0.34228516, -0.4111328, -0.43774414, -0.42871094, -0.39624023, -0.35058594,
      -0.2998047, -0.25, -0.20422363, -0.1640625, -0.12988281, -0.10101318]]
  ].freeze

  def lut(tables) = tables.map { |t| f32(t.flatten + [0.0] * 16) }.join

  # w: int8 rows of `width` bytes. The columns from each of `starts` on, `n` of them, one row after another.
  def bands(w, width, starts, n, rows)
    out = String.new(capacity: starts.size * n * rows.size, encoding: Encoding::BINARY)
    starts.each { |s| rows.each { |r| out << w.byteslice(r * width + s, n) } }
    out
  end

  # Core c's columns of w [k, n].
  def gemm(w, k, n, c, cores, band)
    share = n / cores
    bands(w, n, (c * share...(c + 1) * share).step(64 * band).to_a, 64 * band, 0...k) + lanes(1 / SPLIT, OUT_SCALE)
  end

  # The MLP: gu [k, 2 i] (gate's columns, then up's) and their scales, down [i, nd]; act: the scale act is quantized with.
  def mlp(gu, scales, down, k, i, nd, act, c, cores)
    share = i / cores
    cols = (c * share...(c + 1) * share)
    act = single(act)
    s = cols.step(64).map { |at| f32(scales[at, 64]) + f32(scales[i + at, 64].map { |v| v / act }) }.join
    bands(gu, 2 * i, cols.step(128).flat_map { |at| [at, i + at] }, 128, 0...k) +
      bands(down, nd, 0.step(nd - 1, 128).to_a, 128, cols) +
      lut(SILU) + lanes(ROUND, SPLIT, 1 / SPLIT, SPLIT**-2, OUT_SCALE) + s + lanes(1 / SPLIT)
  end

  # sy: y's column scales, g1 / g2: the gains of the norms of y and of x [h]
  def nq(h, sy, g1, g2)
    lanes(1.0 / h, EPS, EPS, ROUND, SPLIT, 127.0, 1 / 127.0, -1.0, -0.5, 1.5) + lut(RSQRT) + f32(sy) + f32(g1) + f32(g2)
  end
end
