// EXIT: 1
// DIAG: loan-conflict
// An iterator from begin() that is used after push_back conflicts with the vector's write.
#include <algorithm>
#include <vector>
static int f() {
  std::vector<int> v(5);
  auto it = std::max_element(v.begin(), v.end());
  v.push_back(1);
  return *it;
}
int main() { return f(); }
