// A closure that grows the vector its member refers to, built over the vector a reference parameter names, is passed with that
// same vector as the read argument: external memory may be reached twice.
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
 int f(std::vector<unsigned> &a) { W w{a}; return (int)map1(a, w).size(); }
