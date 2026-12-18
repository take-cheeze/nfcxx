// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A pointer element is not a scalar here: ordering pointers of unrelated objects is not described.
#include <algorithm>
#include <vector>
static int f() {
  std::vector<int *> v(3);
  return *std::max_element(v.begin(), v.end()) == nullptr;
}
int main() { return f(); }
