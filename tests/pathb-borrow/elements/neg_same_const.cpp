// EXIT: 1
// DIAG: loan-conflict
#include <vector>
static int use(int &a, int &b) { return a + b; }
int main() {
  std::vector<int> v;
  v.push_back(1);
  int &a = v[1];
  int &b = v[1];
  return use(a, b);
}
