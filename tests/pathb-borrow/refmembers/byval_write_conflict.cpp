// The closure writes the vector its capture refers to, and the same call reads that vector as its other argument.
// EXIT: 3
// DIAG: overlapping mutating call arguments
// ALL: 3
#include <vector>
template <class F>
static void each(const std::vector<unsigned> &a, F f) {
  for (unsigned long i = 0; i < a.size(); i++) f(a[i]);
}
int main() {
  std::vector<unsigned> x;
  x.push_back(1);
  each(x, [&](unsigned v) { x.push_back(v); });
  return (int)x.size();
}
