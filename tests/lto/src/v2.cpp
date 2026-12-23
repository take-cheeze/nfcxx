// unit 2 of the vector program
#include <emmintrin.h>
static int scale(int x) { return x; }
int vsum(const int *a, const int *b) {
  __m128i c = _mm_add_epi32(_mm_loadu_si128((const __m128i *)a), _mm_loadu_si128((const __m128i *)b));
  int t[4]; _mm_storeu_si128((__m128i *)t, c);
  return scale(t[0] + t[1] + t[2] + t[3]);
}
