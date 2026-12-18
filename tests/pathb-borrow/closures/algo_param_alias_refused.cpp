// EXIT: 3
// DIAG: overlapping mutating call arguments require an aliasing contract
// The same vector as the walked parameter and the written one.
#include <algorithm>
#include <vector>
static void collect(const std::vector<int> &in, std::vector<int> &out, int lim) {
  std::for_each(in.begin(), in.end(), [&](int x) {
    if (x > lim) out.push_back(x);
  });
}

int main() {
  std::vector<int> a;
  a.push_back(3);
  collect(a, a, 1);
  return (int)a.size();
}
