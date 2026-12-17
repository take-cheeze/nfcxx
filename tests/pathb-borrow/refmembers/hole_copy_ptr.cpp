// A copy of a closure reached through a pointer parameter, passed with a vector reached through another.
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
 int f(std::vector<unsigned> *a, W *w) { W c = *w; return (int)map1(*a, c).size(); }
