// begin declare variant around friend functions defined in their class.
#include <cstdio>
struct K { int v; explicit K(int x) : v(x) {}
  friend int peek(const K &k) { return k.v; }
  friend K operator+(const K &a, const K &b) { return K(a.v + b.v); }
#pragma omp begin declare variant match(construct={parallel})
  friend int peek(const K &k) { return k.v + 50; }
  friend K operator+(const K &a, const K &b) { return K(a.v * b.v); }
#pragma omp end declare variant
};
int main() { K k{4}; printf("%d %d\n", peek(k), (k + k).v);
#pragma omp parallel num_threads(1)
 printf("%d %d\n", peek(k), (k + k).v); }
