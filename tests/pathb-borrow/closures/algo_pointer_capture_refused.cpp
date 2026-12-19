// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A captured pointer is not a reference member: the closure is not described.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(1);
  int base = 2;
  int *p = &base;
  std::sort(v.begin(), v.end(), [p](int a, int b) { return a + *p < b + *p; });
  return v[0];
}
