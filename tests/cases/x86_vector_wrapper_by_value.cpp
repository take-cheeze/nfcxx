// X86-ONLY: __m128i
// EXPECT: 0
// A class that holds a 16-byte vector, passed and returned by value (simdjson, rapidfuzz)
#include <emmintrin.h>
struct S { __m128i v; };
struct P { S s; int first() const { return _mm_cvtsi128_si32(s.v); } };
__attribute__((noinline)) static S add(S a, S b) { return {_mm_add_epi32(a.v, b.v)}; }
__attribute__((noinline)) static P wrap(int n, S a, int k) { return {add(a, S{_mm_set1_epi32(k + n)})}; }
union W { __m128i v; int i[4]; };
__attribute__((noinline)) static W both(W a) { a.i[1]++; return a; }
int main() {
  S a{_mm_set_epi32(4, 3, 2, 1)};
  W w; w.v = a.v; w = both(w);
  return wrap(1, a, 4).first() == 6 && w.i[1] == 3 && w.i[3] == 4 ? 0 : 1;
}
