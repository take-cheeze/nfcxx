// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A helper whose closure writes one parameter while the algorithm walks another: the summary reads one and writes the other.
#include <algorithm>
#include <vector>
static void collect(const std::vector<int> &in, std::vector<int> &out, int lim) {
  std::for_each(in.begin(), in.end(), [&](int x) {
    if (x > lim) out.push_back(x);
  });
}

int main() {
  std::vector<int> a, b;
  a.push_back(3);
  collect(a, b, 1);
  return (int)b.size();
}
