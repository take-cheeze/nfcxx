// EXPECT: 0
// X86-ONLY: SSE2/AVX2 intrinsics from <immintrin.h>.
// Path B: x86 intrinsics on __m128i/__m256i, with immediates that are constants or only known at run time (the helper
// becomes a switch over the immediate), a vector cast between element types, and a function under target("avx2"), whose
// helpers carry the same target (docs/notes/pathb-vectors.md). The exit code is the number of wrong answers.
#include <immintrin.h>
#include <stdio.h>
#include <string.h>
typedef int v4si __attribute__((vector_size(16)));
typedef float v4sf __attribute__((vector_size(16)));
typedef unsigned char v16qu __attribute__((vector_size(16)));
static const v4si kc = {1, -2, 3, -4};
struct S { int tag; v4si v; };
__attribute__((noinline)) v4si twice(v4si a) { return a + a; }
__attribute__((noinline)) __m128i shuf(__m128i a, int imm) {
  switch (imm) { case 0x1b: return _mm_shuffle_epi32(a, 0x1b); default: return _mm_shuffle_epi32(a, 0x00); }
}
__attribute__((noinline)) __m128i sll(__m128i a, int n) { return _mm_slli_epi32(a, n); }
__attribute__((target("avx2"), noinline)) unsigned avx2_sum(const int* p) {
  __m256i v = _mm256_loadu_si256((const __m256i*)p);
  v = _mm256_permute4x64_epi64(v, 0x4e);
  __m128i lo = _mm256_castsi256_si128(v), hi = _mm256_extracti128_si256(v, 1);
  __m128i s = _mm_add_epi32(lo, hi);
  int out[4]; _mm_storeu_si128((__m128i*)out, s);
  return (unsigned)(out[0] + out[1] * 3 + out[2] * 5 + out[3] * 7);
}
static int bad;
#define CHECK(c) do { if (!(c)) { printf("fail %d\n", __LINE__); bad++; } } while (0)
int main() {
  v4si a = {1, 2, 3, 4}, b = {10, 20, 30, 40};
  v4si c = a + b * 2 - (b >> 1);
  CHECK(c[0] == 16 && c[3] == 64);
  v4si m = a > (v4si){2, 2, 2, 2};
  CHECK(m[0] == 0 && m[2] == -1);
  v4si q = m ? a : b;
  CHECK(q[0] == 10 && q[3] == 4);
  v4si f = a * 3;  // scalar broadcast
  CHECK(f[1] == 6);
  a[2] = 99; CHECK(a[2] == 99);
  a += kc; CHECK(a[0] == 2 && a[1] == 0);
  a = ~a; CHECK(a[0] == -3);
  v4sf fl = (v4sf){1.5f, 2.5f, -1.0f, 0.0f} * 2.0f;
  CHECK(fl[0] == 3.0f && fl[2] == -2.0f);
  v4si bits = (v4si)fl;  // reinterpret
  CHECK(bits[0] == 0x40400000);
  v4si t = twice(kc); CHECK(t[1] == -4);
  struct S s = {7, kc}; s.v *= 2; CHECK(s.v[3] == -8 && s.tag == 7);
  __m128i x = _mm_set_epi32(4, 3, 2, 1);
  __m128i y = shuf(x, 0x1b);
  CHECK(_mm_cvtsi128_si32(y) == 4);
  CHECK(_mm_cvtsi128_si32(sll(x, 3)) == 8);
  v16qu u = (v16qu)_mm_adds_epu8((__m128i)(v16qu){250, 1}, (__m128i)(v16qu){10, 1});
  CHECK(u[0] == 255 && u[1] == 2);
  long long ll = (long long)(__m64)0x0102030405060708LL; CHECK(ll == 0x0102030405060708LL);
  v4si sh = __builtin_shuffle(kc, (v4si){3, 2, 1, 0}); CHECK(sh[0] == -4);
  int arr[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  if (__builtin_cpu_supports("avx2")) CHECK(avx2_sum(arr) == (1 + 5) + (2 + 6) * 3 + (3 + 7) * 5 + (4 + 8) * 7);
  printf("bad=%d\n", bad);
  return bad;
}
