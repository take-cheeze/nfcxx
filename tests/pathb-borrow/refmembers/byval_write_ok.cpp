// A closure that writes through a captured reference (`sum`), passed by value: the call writes the local the member
// refers to, which no other argument touches.
// EXIT: 0
// DIAG: (held 1 0 write)
// ALL: 3
#include <vector>
template <class F>
static void each(const std::vector<unsigned> &a, F f) {
  for (unsigned long i = 0; i < a.size(); i++) f(a[i]);
}
int main() {
  std::vector<unsigned> x;
  x.push_back(1);
  unsigned sum = 0;
  each(x, [&](unsigned v) { sum += v; });
  return (int)sum;
}
