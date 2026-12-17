// EXIT: 3
// DIAG: refused:
// The same through the range constructor.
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
static long f() {
  const long src[4] = {1,2,3,4};
  std::vector<long, A<long>> *v;
  { long counter = 0; v = new std::vector<long, A<long>>(src, src + 2, A<long>(&counter)); }
  delete v;
  return 0;
}
int main() { return f(); }
