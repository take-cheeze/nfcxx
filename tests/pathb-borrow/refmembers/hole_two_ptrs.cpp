// The closure refers to *b, the iterated vector is *a, both reached through pointer parameters: unsafe when a == b.
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <vector>
template <class F>
static std::vector<unsigned> map1(const std::vector<unsigned> &a, F f) {
  std::vector<unsigned> r(a.size());
  for (unsigned long i = 0; i < a.size(); i++) r[i] = f(a[i]);
  return r;
}
struct W { std::vector<unsigned> &v; unsigned operator()(unsigned x) const { v.push_back(x); return x; } };
 int f(std::vector<unsigned> *a, std::vector<unsigned> *b) { W w{*b}; return (int)map1(*a, w).size(); }
