// A closure kept across a call that grows the vector whose element its capture refers to: the second call reads through
// the loan the growth ended.
// EXIT: 1
// DIAG: loan-conflict: x
// ALL: 1
#include <vector>
template <class F>
static unsigned call(F f) { return f(0); }
int main() {
  std::vector<unsigned> x;
  x.push_back(1);
  unsigned &e = x[0];
  auto g = [&e](unsigned i) -> unsigned { return e + i; };
  unsigned a = call(g);
  x.push_back(2);
  return (int)(a + call(g));
}
