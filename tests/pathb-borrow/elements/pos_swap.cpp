// EXIT: 0
// DIAG: ok: local lifetime checks passed
// std::swap(v[0], v[1]) and a function taking two element references.
#include <algorithm>
#include <vector>
static void sw(int &a, int &b) { int t = a; a = b; b = t; }
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  std::swap(v[0], v[1]);
  sw(v[0], v[1]);
  return v[0] == 1 ? 0 : 1;
}
