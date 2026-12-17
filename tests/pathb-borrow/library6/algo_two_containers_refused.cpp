// EXIT: 3
// DIAG: refused: range is not tied to one object
// The ends of the range come from two vectors: no object has that extent.
#include <algorithm>
#include <vector>
static int f() {
  std::vector<int> v(5), w(5);
  return (int)std::count(v.begin(), w.end(), 0);
}
int main() { return f(); }
