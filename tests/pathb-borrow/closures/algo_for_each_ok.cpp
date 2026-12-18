// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A visitor that writes a captured accumulator.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  int sum = 0;
  std::for_each(v.begin(), v.end(), [&](int x) { sum += x; });
  return sum;
}
