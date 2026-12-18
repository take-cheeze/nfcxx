// EXIT: 3
// DIAG: a closure writes the container that the algorithm walks
// A closure that calls a non-const member of the walked vector is a write by contract: refused, not a loan-conflict error.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  v.push_back(1);
  long n = std::count_if(v.begin(), v.end(), [&](int x) { return x < v.back(); });
  return (int)n - 1;
}
