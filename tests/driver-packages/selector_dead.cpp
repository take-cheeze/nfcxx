// Elements that a vector does not have, in dead arms (xsimd in C++14): no error, as with gcc; a live one is.
#include <immintrin.h>
template <int N> int element(__m128i v) {
  if (N < 8) return _mm_extract_epi16(v, N);
  return -1;
}
template <int N> __m128i with(__m128i v, int x) {
  if (N < 8) return _mm_insert_epi16(v, x, N);
  return v;
}
int main() {
  __m128i v = with<9>(with<3>(_mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7), 30), 90);
#ifdef BAD
  return _mm_extract_epi16(v, 9);
#endif
  return element<3>(v) == 30 && element<7>(v) == 7 && element<9>(v) == -1 && element<1>(v) == 1 ? 0 : 1;
}
