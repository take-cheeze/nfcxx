// The "v" constraint of asm operands: any vector register, those of AVX-512 as well (Highway's conversions).
#include <immintrin.h>
__m128i add(__m128i a, __m128i b) { asm("paddd %1, %0" : "+v"(a) : "v"(b)); return a; }
double twice(double d) { asm("addsd %0, %0" : "+v"(d)); return d; }
#define AVX512 __attribute__((target("avx512f,avx512dq")))
AVX512 __m512i convert(__m256 v) {
  __m512i r;
  asm("vcvttps2qq {%1, %0|%0, %1}" : "=v"(r) : "v"(v) :);
  return r;
}
AVX512 int wide() {
  long long out[8];
  _mm512_storeu_si512(out, convert(_mm256_set1_ps(-7.5f)));
  for (long long n : out) if (n != -7) return 0;
  return 1;
}
int main() {
  int sum = _mm_cvtsi128_si32(add(_mm_set1_epi32(40), _mm_set1_epi32(2)));
  return sum == 42 && twice(1.5) == 3 && (!__builtin_cpu_supports("avx512dq") || wide()) ? 0 : 1;
}
