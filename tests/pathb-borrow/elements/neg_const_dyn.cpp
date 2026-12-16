// EXIT: 1
// DIAG: loan-conflict
// A constant index against a dynamic one: they may be the same element.
#include <vector>
static int use(int &a, int &b) { return a + b; }
int main(int argc, char **) {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[(unsigned)argc];
  int &b = v[0];
  return use(a, b);
}
