// The conditions and scores of a variant of a template are numbers of its instance.
#include <cstdio>
template <int N> struct K { static constexpr int k = N; static constexpr bool big() { return N > 2; } };
template <int N> int v1(int i) { return i + 1000 * N; }
template <int N> int v2(int i) { return i + 2000 * N; }
#pragma omp declare variant(v1<N>) match(user={condition(score(N): K<N>::big())})
#pragma omp declare variant(v2<N>) match(user={condition(score(3): N != 1)})
template <int N> int f(int i) { return i; }
namespace n {
int w(int) { return 7; }
constexpr int two = 2;
#pragma omp declare variant(w) match(user={condition(score(two): two == 2)})
int g(int i) { return i; }
}
int main() { std::printf("%d %d %d %d %d\n", f<1>(1), f<2>(1), f<3>(1), f<4>(1), n::g(1)); }
