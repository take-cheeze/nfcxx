/* An intrinsic in a function without its instruction set is an error, as with gcc (configure checks look for it); one in a dead arm is none. */
#include <immintrin.h>
int cpu(void);
__attribute__((target("avx2,fma"))) static int ok(void) { __m256i m = _mm256_set1_epi32(7); __m256 f = _mm256_setzero_ps(); f = _mm256_fmadd_ps(f, f, f); return _mm256_extract_epi16(m, 5) + (int)_mm256_cvtss_f32(f); }
__attribute__((target("avx512vl,avx512bw"))) int ok5(void) { __m256i m = _mm256_set1_epi32(7); return _mm256_test_epi16_mask(m, m); }
#pragma GCC push_options
#pragma GCC target("sse4.1")
int sse(__m128i a) { return _mm_extract_epi32(a, 1) + _mm_testz_si128(a, a); }
#pragma GCC pop_options
int base(__m128i a) { return _mm_cvtsi128_si32(_mm_add_epi32(a, a)); }
int main(void) {
  if (0) { __m256i m = _mm256_set1_epi32(7); return _mm_cvtsi128_si32(_mm256_castsi256_si128(m)); }
#ifdef BAD
  { __m256i m = _mm256_set1_epi32(7); return _mm_cvtsi128_si32(_mm256_castsi256_si128(m)) - 7; }
#endif
  return __builtin_cpu_supports("avx2") ? ok() - 7 : 0;
}
