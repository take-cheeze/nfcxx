// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A range from two vectors: the algorithm's body asks the distance of two unrelated places; no contract ties the pair, so the call is refused.
#include <algorithm>
#include <vector>
int main() {
  std::vector<bool> v, w;
  v.assign(64, true);
  w.assign(1, true);
  std::reverse(v.begin(), w.end());
  return 0;
}
