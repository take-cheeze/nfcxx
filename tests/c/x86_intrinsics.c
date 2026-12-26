// EXPECT: 0
/* gcc's intrinsics in C (always_inline gnu_inline functions of its headers, which no library defines), and the dialects of an asm template */
#if defined(__x86_64__)
#include <immintrin.h>
#include <string.h>
static __m128i half(const void *p) { return _mm_loadu_si128((const __m128i *)p); }
__attribute__((target("ssse3,sse4.1"))) static int shuffled(__m128i v)
{
	return _mm_extract_epi32(_mm_shuffle_epi8(v, _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)), 1);
}
static int swapped(int a, int b)
{
	__asm__("xchg{l}\t{%0, %1|%1, %0}" : "+r"(a), "+r"(b));
	return a * 100 + b;
}
static int braces(void)
{
	const char *s;
	__asm__("{lea|lea}{q|}\t{1f(%%rip), %0|%0, 1f[rip]}\n\tjmp\t2f\n1:\t.asciz \"%{a%|b%}\"\n2:" : "=r"(s));
	return strcmp(s, "{a|b}");
}
int main(void)
{
	unsigned char a[16], b[16];
	int i;
	for (i = 0; i < 16; i++) a[i] = i;
	_mm_storeu_si128((__m128i *)b, _mm_add_epi8(half(a), _mm_set1_epi8(1)));
	if (b[0] != 1 || b[15] != 16) return 1;
	if (_mm_movemask_epi8(_mm_cmpeq_epi8(half(a), half(b))) != 0) return 2;
	if (__builtin_cpu_supports("sse4.1") && __builtin_cpu_supports("ssse3") && shuffled(half(a)) != 0x08090a0b) return 3;
	if (_bswap(0x01020304) != 0x04030201 || _lrotl(1UL, 4) != 16) return 4;
	return swapped(1, 2) != 201 ? 5 : braces() ? 6 : 0;
}
#else
int main(void) { return 0; }
#endif
