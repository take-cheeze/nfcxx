// EXIT: 1
// DIAG: loan-conflict
// A reference to an element of a vector built from an initializer_list is stale once the vector is appended to.
#include <vector>
static int f() {
  std::vector<long> v{1, 2, 3};
  long &r = v[0];
  v.push_back(4);
  return (int)r;
}
int main() { return f(); }
