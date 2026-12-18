// EXIT: 3
// DIAG: refused:
// A vector with a stateful allocator is not plain, so moving it into a vector of vectors keeps its allocator.
#include <vector>
#include <utility>
#include <cstdlib>
#include <cstddef>
template <class T> struct A {
  using value_type = T; long *cnt;
  A(long *c = nullptr):cnt(c){} template <class U> A(const A<U>&o):cnt(o.cnt){}
  T *allocate(std::size_t n) { return static_cast<T*>(std::malloc(n * sizeof(T))); }
  void deallocate(T *p, std::size_t) { if (cnt) ++*cnt; std::free(p); }
  template <class U> bool operator==(const A<U>&) const { return true; }
  template <class U> bool operator!=(const A<U>&) const { return false; }
};
using V = std::vector<long, A<long>>;
static long f() {
  std::vector<V> outer;
  {
    long counter = 0;
    V in({1L, 2L}, A<long>(&counter));
    outer.push_back(std::move(in));     // plain "vector of long" moved: keeps allocator with &counter
  }
  return 0;                              // outer dtor -> deallocate writes dead counter
}
int main() { return f(); }
