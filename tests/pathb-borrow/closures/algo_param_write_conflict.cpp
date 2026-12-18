// EXIT: 1
// DIAG: loan-conflict
// The helper's closure appends to its parameter: the caller's reference into it is invalidated.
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
  b.push_back(1);
  int &r = b[0];
  collect(a, b, 1);
  return r;
}
