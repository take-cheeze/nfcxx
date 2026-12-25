#!/usr/bin/env ruby
# frozen_string_literal: true
# The values of nx_attention (scripts/uopgen/targets/onnx_dsp_ops.rb) without a board: the generated kernel compiled for this
# machine, with the 17 HVX intrinsics it uses written in C, against softmax(q @ k * scale + mask) @ v in double precision.
# qemu-hexagon does not run HVX qf32, so what this covers is the kernel's control flow and indexing (which key blocks a mask row
# leaves open, the heads, the tiles, the split over threads); qf32 is plain float here, and l2fetch is left out. Every operand ends
# at an unmapped page: a read or write past it crashes. The arithmetic, speed and the HMX kernels (the 64-row int4 GEMM) need a
# board: tests/uop/hexagon_board. Needs a clang (CLANG, e.g. clang-19): ext_vector_type.
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

CC = ENV.fetch("CLANG") do
  puts "skip: CLANG not set (nx_attention's values)"
  exit
end
OPS = UopGen::OnnxDSPOps

SHIM = <<~C
  typedef int HVX_Vector __attribute__((ext_vector_type(32)));
  typedef float hf_ __attribute__((ext_vector_type(32)));
  typedef unsigned char hb_ __attribute__((ext_vector_type(128)));
  typedef hb_ HVX_VectorPred; /* a byte a lane, 255 or 0 */
  #define F1(name, e) static inline HVX_Vector name(HVX_Vector a) { hf_ x = (hf_)a; return (HVX_Vector)(e); }
  #define F2(name, e) static inline HVX_Vector name(HVX_Vector a, HVX_Vector b) { hf_ x = (hf_)a, y = (hf_)b; return (HVX_Vector)(e); }
  #define I2(name, T, e) static inline HVX_Vector name(HVX_Vector a, T b) { return (e); }
  F2(Q6_Vqf32_vadd_Vqf32Vqf32, x + y) F2(Q6_Vqf32_vadd_Vqf32Vsf, x + y) F2(Q6_Vqf32_vadd_VsfVsf, x + y)
  F2(Q6_Vqf32_vsub_Vqf32Vsf, x - y) F2(Q6_Vqf32_vsub_VsfVsf, x - y) F2(Q6_Vqf32_vmpy_VsfVsf, x * y) F1(Q6_Vsf_equals_Vqf32, x)
  I2(Q6_Vw_vadd_VwVw, HVX_Vector, a + b) I2(Q6_Vw_vsub_VwVw, HVX_Vector, a - b) I2(Q6_V_vxor_VV, HVX_Vector, a ^ b)
  I2(Q6_Vw_vasl_VwR, int, a << b)
  static inline HVX_Vector Q6_V_vsplat_R(int x) { return (HVX_Vector)x; }
  static inline HVX_Vector Q6_V_vzero(void) { return (HVX_Vector)0; }
  static inline HVX_VectorPred Q6_Q_vsetq_R(int n) { hb_ q; for (int i = 0; i < 128; i++) q[i] = i < n ? 255 : 0; return q; }
  static inline HVX_VectorPred Q6_Q_not_Q(HVX_VectorPred q) { return ~q; }
  static inline HVX_Vector Q6_V_vmux_QVV(HVX_VectorPred q, HVX_Vector a, HVX_Vector b) { return (HVX_Vector)((q & (hb_)a) | (~q & (hb_)b)); }
  /* the 128 bytes from byte n on of b, then a */
  static inline HVX_Vector Q6_V_valign_VVI(HVX_Vector a, HVX_Vector b, int n) {
    hb_ r; for (int i = 0; i < 128; i++) r[i] = i + n < 128 ? ((hb_)b)[i + n] : ((hb_)a)[i + n - 128]; return (HVX_Vector)r;
  }
C

# prints the largest error over the rms of the reference
def main_c(name, nt, g, h, m, k, n, d, scale, scratch)
  <<~C
    #include <math.h>
    #include <stdio.h>
    #include <stdlib.h>
    #include <string.h>
    #include <sys/mman.h>
    #include <unistd.h>
    enum { G = #{g}, H = #{h}, M = #{m}, K = #{k}, N = #{n}, D = #{d} };
    static float* operand(size_t floats) { /* its end is a page's end, the next page is unmapped */
      const size_t pg = (size_t)sysconf(_SC_PAGESIZE), bytes = floats * 4, up = (bytes + pg - 1) / pg * pg;
      char* p = mmap(0, up + pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (p == MAP_FAILED || mprotect(p + up, pg, PROT_NONE)) exit(2);
      return (float*)(p + up - bytes);
    }
    static unsigned long long seed = 7;
    static unsigned rnd(void) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (unsigned)(seed >> 33); }
    static float* noise(size_t floats) { float* p = operand(floats); for (size_t i = 0; i < floats; i++) p[i] = rnd() / 1073741824.0f - 1; return p; }
    int main(void) {
      float *q = noise(G * H * M * K), *kt = noise(G * K * N), *v = noise(G * N * D), *mask = operand(M * N), *y = operand(G * H * M * D), *s = operand(#{scratch});
      memset(y, 255, sizeof(float) * G * H * M * D); /* NaN: a row that is never written shows */
      for (int r = 0; r < M; r++) {
        float* t = mask + r * N;
        for (int j = 0; j < N; j++) t[j] = r == 1 ? 0 : -1e9f; /* row 1 sees every key, row 2 none (with q 0: the plain mean) */
        if (r == 0) t[N / 2 + 5] = 0;
        for (int b = r % (N / 32 < 8 ? N / 32 : 8); r > 2 && b >= 0; b--) { /* the others 1 to 8 blocks, with first and last ones */
          const int at = b ? (int)(rnd() % (N / 32)) : r % 3 == 0 ? 0 : r % 3 == 1 ? N / 32 - 1 : (int)(rnd() % (N / 32));
          for (int j = r % 2 ? 7 : 0; j < 32; j++) t[at * 32 + j] = 0;
        }
      }
      for (int i = 0; i < G * H; i++) memset(q + (i * M + 2) * K, 0, sizeof(float) * K);
      for (int core = #{nt} - 1; core >= 0; core--) #{name}(y, q, kt, mask, v, s, core);
      double worst = 0, sum = 0;
      static double p[N], o[D];
      for (int i = 0; i < G * H * M; i++) {
        const int g = i / (H * M);
        const float *a = q + i * K, *t = mask + i % M * N, *kg = kt + g * K * N, *vg = v + g * N * D;
        double mx = -INFINITY, z = 0;
        memset(p, 0, sizeof p); memset(o, 0, sizeof o);
        for (int kk = 0; kk < K; kk++) for (int j = 0; j < N; j++) p[j] += (double)a[kk] * kg[kk * N + j];
        for (int j = 0; j < N; j++) { p[j] = p[j] * #{scale} + t[j]; if (p[j] > mx) mx = p[j]; }
        for (int j = 0; j < N; j++) z += p[j] = exp(p[j] - mx);
        for (int j = 0; j < N; j++) if (p[j] > 0) for (int c = 0; c < D; c++) o[c] += p[j] / z * vg[j * D + c];
        for (int c = 0; c < D; c++) {
          const double e = fabs(y[i * D + c] - o[c]);
          if (!(e <= worst)) worst = e; /* (NaN too) */
          sum += o[c] * o[c];
        }
      }
      printf("%g", worst / sqrt(sum / (G * H * M * D)));
    }
  C
end

def error(dir, tag, g, h, m, k, n, d)
  scale = 1.0 / Math.sqrt(k)
  name, src, nt = OPS.attention(g, h * m, m, k, n, d, scale)
  src = UopGen::DSPGraph.body(src)
  src = yield(src) if block_given?
  src = src.gsub(/__asm__ volatile\("l2fetch[^;]*;/, ";").gsub(/^#include <(hexagon_types|hvx_hexagon_protos)\.h>$/, "")
  file = File.join(dir, tag)
  scratch = OPS.attention_scratch(g, h * m, m, n)
  File.write("#{file}.c", SHIM + src + main_c(name, [nt.to_i, 1].max, g, h, m, k, n, d, format("%.17g", scale), scratch))
  system(CC, "-O2", "-ffp-contract=off", "-Wno-everything", "#{file}.c", "-o", file, "-lm", exception: true)
  out = IO.popen([file], &:read)
  abort "FAIL: #{tag}: the kernel crashed (an access past an operand?)" unless $?.success?
  out.to_f.nan? ? Float::INFINITY : out.to_f
end

#      [key heads, query heads of each, rows, head size, keys, values' size]
CASES = { "32 rows" => [4, 6, 32, 128, 1120, 128], "48 rows" => [4, 6, 48, 64, 1120, 128], "64 rows" => [4, 6, 64, 128, 1120, 128],
          "64 rows, 4224 keys" => [2, 6, 64, 32, 4224, 64], "an odd vector of values" => [2, 3, 64, 32, 544, 96],
          "64 rows, 4 rows a tile" => [4, 6, 64, 64, 256, 128], "8 rows, 4 rows a tile" => [4, 6, 8, 64, 256, 128],
          "a key head a query head" => [12, 1, 32, 64, 1120, 64], "the same, 4 rows a tile" => [12, 1, 8, 64, 256, 64] }.freeze
LIMIT = 2e-5
Dir.mktmpdir do |dir|
  runs = CASES.map.with_index { |(what, c), i| [what, Thread.new { error(dir, "k#{i}", *c) }] }
  # the check itself: a kernel that forgets the last of an odd number of open blocks must not pass
  broken = Thread.new { error(dir, "broken", *CASES["64 rows"]) { |s| s.sub("for (; e < nl; e++) {", "for (; e < nl - 1; e++) {").tap { |t| abort "FAIL: the loop to break is gone" if t == s } } }
  runs.each do |what, t|
    e = t.value
    puts format("  %-26s largest error / rms %.1e", what, e)
    abort "FAIL: nx_attention, #{what}: off by #{e} of the rms (at most #{LIMIT})" unless e <= LIMIT
  end
  abort "FAIL: a broken kernel passes (#{broken.value})" unless broken.value > 100 * LIMIT
end
puts "test_attention_values: #{CASES.size} shapes passed"
