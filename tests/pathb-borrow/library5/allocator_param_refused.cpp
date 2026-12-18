// EXIT: 3
// DIAG: refused:
// The same through an allocator parameter.
#include <vector>
#include <cstdlib>
#include <cstddef>
template <class T> struct A {
  using value_type = T; long *cnt;
  A(long *c):cnt(c){} template <class U> A(const A<U>&o):cnt(o.cnt){}
  T *allocate(std::size_t n) { return static_cast<T*>(std::malloc(n * sizeof(T))); }
  void deallocate(T *p, std::size_t) { ++*cnt; std::free(p); }
  template <class U> bool operator==(const A<U>&) const { return true; }
  template <class U> bool operator!=(const A<U>&) const { return false; }
};
struct Holder { std::vector<long, A<long>> v; Holder(A<long> a):v({1L,2L}, a) {} };
static Holder *mk() { long counter = 0; return new Holder(A<long>(&counter)); }
int main() { Holder *h = mk(); delete h; return 0; }
