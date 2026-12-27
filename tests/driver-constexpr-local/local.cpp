// constexpr members of a local class of a function template: with some arguments they cannot be constant (as fmt's get_container)
#include <cstdio>
struct N { N(int i) : v(i) {} N(const N &o) : v(o.v) {} int v; };
struct L { int v; };
template <class O> int f(O o) {
  struct A : O {
    constexpr A(O b) : O(b) {}
    constexpr int plus(O b, int i) const { return i + b.v; }
    struct B { O o; constexpr B(O b) : o(b) {} };
  };
  return A(o).plus(o, 1) + typename A::B(o).o.v;
}
template <class O> int g(O o) {
  auto h = [](auto p) { struct A { O q; constexpr A(O b) : q(b) {} }; return A(p).q.v; };
  return h(o);
}
#ifdef ERROR
void plain() { struct A { constexpr A(N) {} }; }
#endif
int main() { printf("%d %d %d\n", f(N(3)), f(L{4}), g(N(5))); }
