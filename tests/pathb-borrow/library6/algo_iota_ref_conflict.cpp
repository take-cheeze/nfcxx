// EXIT: 1
// DIAG: loan-conflict
// iota writes the elements through begin()'s exclusive loan: a reference to one that is used afterwards conflicts.
#include <numeric>
#include <vector>
static int f() {
  std::vector<int> v(5);
  int &r = v[0];
  std::iota(v.begin(), v.end(), 0);
  return r;
}
int main() { return f(); }
