// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A helper that walks its parameter and writes a local through the closure: the closure holds the local's address only.
#include <algorithm>
#include <vector>
static int count_above(const std::vector<int> &in, int lim) {
  int n = 0;
  std::for_each(in.begin(), in.end(), [&](int x) {
    if (x > lim) n++;
  });
  return n;
}
int main() {
  std::vector<int> a;
  a.push_back(3);
  return count_above(a, 1);
}
