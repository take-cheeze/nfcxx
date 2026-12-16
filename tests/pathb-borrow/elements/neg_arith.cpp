// EXIT: 1
// DIAG: loan-conflict
// A pointer derived from &v[0] by arithmetic reaches v[1]: it is no longer apart from v[1].
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int *p = &v[0];
  int *q = p + 1;
  int &b = v[1];
  *q = 3;
  return b;
}
