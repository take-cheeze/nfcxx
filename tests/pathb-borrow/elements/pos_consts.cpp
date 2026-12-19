// EXIT: 0
// DIAG: ok: local lifetime checks passed
// References to elements at different constant indices of one vector are live together.
#include <vector>
static int use(int &a, int &b) { return a + b; }
int main() {
  std::vector<int> v;
  for (int i = 0; i < 8; i++) v.push_back(i);
  int &a = v[0];
  int &b = v[1];
  int &c = v[2];
  int &d = v[5];
  a = 5;
  d = a + c;
  return use(a, b) + use(c, d);
}
