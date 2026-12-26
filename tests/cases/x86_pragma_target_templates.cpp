// PATHB-ONLY: the options of the pragma on templates
// X86-ONLY: function templates and member templates under #pragma GCC target have its options in their instances, as simdjson's have
// EXPECT: 0
#include <immintrin.h>
#pragma GCC push_options
#pragma GCC target("avx2,bmi,pclmul,lzcnt,popcnt")
namespace hs { namespace {
template <class T> struct base { __m256i v;
  template <int N = 1> inline T prev(const T p) const { return T{{_mm256_alignr_epi8(v, _mm256_permute2x128_si256(p.v, v, 0x21), 16 - N)}}; }
  int first() const { return _mm256_extract_epi32(_mm256_permute2x128_si256(v, v, 0x21), 0); } };
struct s8 : base<s8> {};
template <int N> long direct(const long *p) { __m256i a = _mm256_loadu_si256((const __m256i *)p); return _mm256_extract_epi64(_mm256_permute2x128_si256(a, a, N), 0); }
long run(const char *p) { s8 a{{_mm256_loadu_si256((const __m256i *)p)}}, b{{_mm256_loadu_si256((const __m256i *)(p + 32))}}; s8 c = b.prev<3>(a); char o[32]; _mm256_storeu_si256((__m256i *)o, c.v); return o[0] * 1000 + o[5] + b.first() + direct<0x11>((const long *)p); }
template <class T> struct out { __m256i v; int f() const; template <int N> int g() const; };
template <class T> int out<T>::f() const { return _mm256_extract_epi32(_mm256_permute2x128_si256(v, v, 0x21), 0); }
template <class T> template <int N> int out<T>::g() const { return _mm256_extract_epi32(_mm256_permute2x128_si256(v, v, 0x21), N); }
int more(const int *p) { out<int> o{_mm256_loadu_si256((const __m256i *)p)}; return o.f() * 10 + o.g<1>(); }
} }
#pragma GCC pop_options
int main() {
  if (!__builtin_cpu_supports("avx2")) return 0;
  char p[64];
  int q[8];
  for (int i = 0; i < 64; i++) p[i] = i;
  for (int i = 0; i < 8; i++) q[i] = i;
  return hs::run(p) == 1663540289182413738 && hs::more(q) == 45 ? 0 : 1;
}
