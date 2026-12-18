// EXIT: 3
// DIAG: refused: iterators are not tied to one object
// A hand-written loop whose end belongs to another vector.
#include <vector>
int main() {
  std::vector<bool> v, w;
  v.assign(64, true);
  w.assign(1, true);
  int n = 0;
  for (auto it = v.begin(); it != w.end(); ++it) n += *it;
  return n;
}
