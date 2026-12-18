// EXIT: 3
// DIAG: refused: range is not tied to one object
// Two elements of one outer vector are two objects: the iterators' owner loan is the outer vector's, but they carry an element's tag, so the
// range is refused (a range over one element of a nested vector is refused too: the tag does not say which pointer is the owner's).
#include <algorithm>
#include <vector>
static int f() {
  std::vector<std::vector<int>> vv(2);
  vv[0].resize(3);
  vv[1].resize(3);
  return (int)std::count(vv[0].begin(), vv[1].end(), 0);
}
int main() { return f(); }
