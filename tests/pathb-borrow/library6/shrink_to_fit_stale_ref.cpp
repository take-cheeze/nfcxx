// EXIT: 1
// DIAG: loan-conflict
// shrink_to_fit reallocates: a reference to an element that is used afterwards conflicts with the write.
#include <vector>
static int f() {
  std::vector<int> v(5);
  int &r = v[0];
  v.shrink_to_fit();
  return r;
}
int main() { return f(); }
