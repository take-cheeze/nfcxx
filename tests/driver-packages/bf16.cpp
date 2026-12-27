// The intrinsics with bfloat16 vectors and scalars (Highway): each is called where the machine has them.
#include <immintrin.h>
typedef __bf16 T;
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl,avx512bw"))) __m128i a(__m128 v) { return (__m128i)_mm_cvtneps_pbh(v); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl,avx512bw"))) __m128i b(__m128 v, __m128 w) { return (__m128i)_mm_cvtne2ps_pbh(v, w); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl,avx512bw"))) __m256i b2(__m256 v, __m256 w) { return (__m256i)_mm256_cvtne2ps_pbh(v, w); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl,avx512bw,avx512f"))) __m512i b3(__m512 v, __m512 w) { return (__m512i)_mm512_cvtne2ps_pbh(v, w); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl,avx512bw,avx512f"))) __m256i b4(__m512 v) { return (__m256i)_mm512_cvtneps_pbh(v); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl"))) __m128i b5(__m256 v) { return (__m128i)_mm256_cvtneps_pbh(v); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl"))) __m128 c(__m128 v, __m128i w, __m128i x) { return _mm_dpbf16_ps(v, (__m128bh)w, (__m128bh)x); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl"))) float d(T x) { return _mm_cvtsbh_ss(x); }
__attribute__((noinline)) __attribute__((target("avx512bf16,avx512vl"))) T e(float x) { return _mm_cvtness_sbh(x); }
int main() {
  if (!__builtin_cpu_supports("avx512bf16") || !__builtin_cpu_supports("avx512vl")) return 0;
  __m128i r = a(_mm_setr_ps(1, 2, -3, 0.5f));   // the high halves of the floats
  if (_mm_extract_epi16(r, 0) != 0x3f80 || _mm_extract_epi16(r, 2) != 0xc040 || _mm_extract_epi16(r, 3) != 0x3f00) return 1;
  return d(e(2.5f)) == 2.5f && _mm_cvtss_f32(c(_mm_set1_ps(1), r, r)) == 1 + 1 + 4 ? 0 : 2;
}
