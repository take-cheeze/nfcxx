// EXIT: 3
// DIAG: refused: range is not tied to one object
// Two iterator parameters name no object the checker can see: the range is refused (a vector parameter's begin() and end() are accepted).
#include <algorithm>
#include <vector>
static int f(std::vector<int>::iterator a, std::vector<int>::iterator b) { return (int)std::count(a, b, 1); }
int main() {
  std::vector<int> v(3);
  return f(v.begin(), v.end());
}
