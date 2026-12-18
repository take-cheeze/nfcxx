// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// An algorithm with an output iterator and a closure is not described: the output extent is not known.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v, o;
  v.push_back(3);
  v.push_back(1);
  o.resize(1);
  int k = 2;
  std::transform(v.begin(), v.end(), o.begin(), [&](int x) { return x * k; });
  return 0;
}
