// EXIT: 1
// DIAG: loan-conflict
// i - 1 + 1 names the element v[i] again: the variable changed between the two loads.
#include <vector>
static int use(int &a, int &b) { return a + b; }
int main(int argc, char **) {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  unsigned i = (unsigned)argc;
  int &a = v[i];
  i = i - 1;
  int &b = v[i + 1];
  return use(a, b);
}
