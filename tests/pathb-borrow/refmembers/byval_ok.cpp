// A lambda passed by value whose captures are reference members: the callee's copy refers to the caller's locals, which
// outlive the call; map1 reads through the captured vector and the call checks that access.
// EXIT: 0
// DIAG: (held 2 0 read)
// ALL: 3
#include <vector>
template <class F>
static std::vector<unsigned> map1(const std::vector<unsigned> &a, F f) {
  std::vector<unsigned> r(a.size());
  for (unsigned long i = 0; i < a.size(); i++) r[i] = f(a[i]);
  return r;
}
int main() {
  std::vector<unsigned> x, bias;
  x.push_back(1);
  bias.push_back(2);
  unsigned k = 3;
  auto r = map1(x, [&](unsigned v) { return v + k + bias[0]; });
  return (int)r.size();
}
