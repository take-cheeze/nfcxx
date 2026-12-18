// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A std::function comparator is not a closure the checker can see into.
#include <algorithm>
#include <functional>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(1);
  int base = 2;
  std::function<bool(int, int)> cmp = [&](int a, int b) { return a + base < b + base; };
  std::sort(v.begin(), v.end(), cmp);
  return v[0];
}
