// EXIT: 1
// DIAG: use-after-scope
// The closure refers to a local that has ended.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(2);
  v.push_back(1);
  int *p;
  {
    int n = 5;
    p = &n;
  }
  int &r = *p;
  std::sort(v.begin(), v.end(), [&](int a, int b) { return a + r < b; });
  return v[0];
}
