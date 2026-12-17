// The closure's copy reads the vector its capture refers to, and the call grows that vector in the same statement
// through another argument: the access through the member and the write overlap.
// EXIT: 3
// DIAG: overlapping mutating call arguments
// ALL: 3
#include <vector>
template <class F>
static void each(std::vector<unsigned> &a, F f) {
  for (unsigned long i = 0; i < a.size(); i++) a[i] = f(a[i]);
}
int main() {
  std::vector<unsigned> x;
  x.push_back(1);
  each(x, [&](unsigned v) { return v + x[0]; });
  return (int)x.size();
}
