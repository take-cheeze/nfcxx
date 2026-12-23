// unit 1 of the vector program (tests/lto/run.sh): SSE2 intrinsics, which Path B compiles as GNU vector helpers (a native object per unit)
#include <cstdio>
#include <emmintrin.h>
int vsum(const int *a, const int *b);
static int scale(int x) { return x * 2; }
int vdiff0(const int *a, const int *b) {
  __m128i c = _mm_sub_epi32(_mm_loadu_si128((const __m128i *)b), _mm_loadu_si128((const __m128i *)a));
  int t[4]; _mm_storeu_si128((__m128i *)t, c);
  return t[0];
}
int main() {
  int a[4] = {1, 2, 3, 4}, b[4] = {10, 20, 30, 40};
  int s = vsum(a, b) + vdiff0(a, b) + scale(1);
  std::printf("%d\n", s);
  return s == 110 + 9 + 2 ? 0 : 1;
}
