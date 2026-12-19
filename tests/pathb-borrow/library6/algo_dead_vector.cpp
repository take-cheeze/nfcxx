// EXIT: 1
// DIAG: inactive-loan
// The result of remove points into a vector that ended with its scope.
#include <algorithm>
#include <vector>
static int f() {
  std::vector<int>::iterator it;
  {
    std::vector<int> t(3);
    it = std::remove(t.begin(), t.end(), 1);
  }
  return *it;
}
int main() { return f(); }
