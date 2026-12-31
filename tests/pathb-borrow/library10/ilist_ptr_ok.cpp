// EXIT: 0
// A std::vector of pointers built from an initializer list: the constructor copies the list's pointers into the vector's storage,
// as push_back keeps one, so each must be external or null at the call. Pointers that came in as parameters, the address of a
// global, a function's address and null qualify. (count and first are checked, and get no summary: a summary's pointer argument is
// the caller's memory, which may be a local. So main does not call them.)
#include <vector>
struct U { int v; };
U g;
int one() { return 1; }
unsigned long count(const U *x, const U *y) {
  std::vector<const U *> v{x, y, &g, nullptr};
  return v.size();
}
int first(const U *x) {
  std::vector<const U *> v{x};
  const U *p = v[0];
  return p ? 1 : 0;
}
int call() {
  std::vector<int (*)()> v{one, one};
  return (int)v.size();
}
int main() { return call() - 2; }
