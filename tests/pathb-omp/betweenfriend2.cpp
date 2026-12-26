// begin declare variant around friend functions defined in a class template.
#include <cstdio>
template <class T, int N = 1> struct K { T v;
  friend T peek(const K &k) { return k.v; }
  friend K operator+(const K &a, const K &b) { return K{(T)(a.v + b.v)}; }
#pragma omp begin declare variant match(construct={parallel})
  friend T peek(const K &k) { return k.v + 50 * N; }
  friend K operator+(const K &a, const K &b) { return K{(T)(a.v * b.v)}; }
#pragma omp end declare variant
  T twice() const { return peek(*this) * 2; }
};
int main() { K<int> k{4}; K<long, 2> l{5}; printf("%d %d %ld %ld %d\n", peek(k), (k + k).v, peek(l), (l + l).v, k.twice());
#pragma omp parallel num_threads(1)
 printf("%d %d %ld %ld\n", peek(k), (k + k).v, peek(l), (l + l).v); }
