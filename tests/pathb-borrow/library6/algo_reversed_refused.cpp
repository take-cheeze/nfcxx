// EXIT: 3
// DIAG: refused: range is not tied to one object
#include <algorithm>
#include <vector>
static int f(std::vector<int> &v) {
  auto b = v.begin();
  auto e = v.end();
  return (int)std::count(e, b, 1);
}
int main() { std::vector<int> v(10, 1); return f(v); }
