// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A comparator that captures a local by reference: the call reads it through the closure's reference member.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(1);
  int base = 2;
  std::sort(v.begin(), v.end(), [&](int a, int b) { return a + base < b + base; });
  return v[0];
}
