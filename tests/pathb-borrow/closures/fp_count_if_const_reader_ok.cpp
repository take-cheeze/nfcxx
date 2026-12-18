// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A closure that reads the walked vector through a const reference does not conflict with the algorithm's own iterator loans.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(1);
  const std::vector<int> &cv = v;
  long n = std::count_if(v.begin(), v.end(), [&](int x) { return x < cv.back(); });
  return (int)n - 1;
}
