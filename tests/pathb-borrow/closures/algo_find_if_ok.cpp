// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A predicate over a captured key; the result iterator is moved within the vector.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  int key = 3;
  std::vector<int>::iterator it = std::find_if(v.begin(), v.end(), [&](int x) { return x == key; });
  return it == v.end() ? 1 : *it;
}
