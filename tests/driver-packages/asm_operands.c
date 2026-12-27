/* Inline assembly of upb and Highway: %cc, %v, {att|intel}, "X" with a function, and vector operands. */
#include <immintrin.h>
#include <stdio.h>
static int constructed;
__attribute__((weak, used, visibility("hidden"))) void ctor(void) {
  __asm__ volatile(".pushsection .init_array,\"aw\",@init_array\n.dc.a %cc0\n.popsection\n" : : "X"(ctor));
  constructed = 1;
}
__attribute__((noinline)) long low(double d) { long r; __asm__("%vcvttsd2si {%1, %0|%0, %1}" : "=r"(r) : "x"(d)); return r; }
__attribute__((noinline)) long low_vector(__m128d d) { long r; __asm__("%vcvttsd2si {%1, %0|%0, %1}" : "=r"(r) : "x"(d)); return r; }
__attribute__((noinline)) __m128i add(__m128i a, __m128i b) { __asm__("paddd %[b], %[a]" : [a] "+x"(a) : [b] "x"(b)); return a; }
__attribute__((noinline)) int barrier(__m128i a) { __asm__ volatile("" : : "x"(a) : "memory"); return 3; }
__attribute__((noinline)) int braces(long a) { int r; __asm__("{lea 1(%1), %0|lea %0, [%1+1]} # %{x%}" : "=r"(r) : "r"(a)); return r; }
int main(void) {
  int o[4];
  __m128i s = add(_mm_set1_epi32(5), _mm_setr_epi32(1, 2, 3, 4));
  _mm_storeu_si128((__m128i *)o, s);
  printf("%d %ld %ld %d %d %d %d\n", constructed, low(42.7), low_vector(_mm_set1_pd(-3.5)), o[0], o[3], barrier(s), braces(4));
  return !(constructed && low(42.7) == 42 && low_vector(_mm_set1_pd(-3.5)) == -3 && o[0] == 6 && o[3] == 9 && barrier(s) == 3 && braces(4) == 5);
}
