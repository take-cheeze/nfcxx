// EXIT: 3
// DIAG: refused:
// A stateful allocator holding a local address is copied into the vector: only std::allocator<T> vectors are described.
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
  std::vector<long, A<long>> *v;
  { long counter = 0; v = new std::vector<long, A<long>>({1L,2L,3L}, A<long>(&counter)); }
  delete v;      // deallocate writes through dangling &counter
  return 0;
}
int main() { return f(); }
