// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// In-place transform is refused (no contract), not an error from the two live begin() loans.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  std::transform(v.begin(), v.end(), v.begin(), [](int x) { return x * 2; });
  return 0;
}
