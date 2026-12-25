// 5i is a std::complex<double> with that literal operator visible, and an integer _Complex without one (cintcxx.cpp), as are all the
// suffixes that no operator has; literals.out is what g++ prints
#include <cstdio>
#include <complex>
#define P(e) { auto v = e; printf("%-6s %zu %d\n", #e, sizeof v, (int)__imag__ v); }
static void plain() { P(5j) P(7ui) P(0x1Fj) P(3ulli) P(0b11j) P(1'000j) P(0j) P(12lj) P(017j) }
int main() {
  using namespace std::complex_literals;
  auto a = 5i, b = 5.0i; printf("%zu %g %g\n", sizeof a, a.imag(), b.imag());
  P(5j) P(4ui) P(4li)
  plain();
}
