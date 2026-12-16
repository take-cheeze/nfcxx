// EXIT: 1
// DIAG: loan-conflict
// Two dynamic indices that are not provably different (a local vector).
#include <vector>
static int use(int &a, int &b) { return a + b; }
int main(int argc, char **) {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  unsigned i = (unsigned)argc, j = (unsigned)argc + 1;
  int &a = v[i];
  int &b = v[j];
  return use(a, b);
}
