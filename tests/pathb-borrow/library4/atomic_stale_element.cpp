// EXIT: 1
// DIAG: loan-conflict
// An atomic update through a pointer into a vector's elements still needs the vector's loan: a push_back (which may move the
// elements) between taking the pointer and the update conflicts.
#include <vector>
static int f() {
  std::vector<int> v(1);
  int *p = &v[0];
  v.push_back(2);
  return (int)__atomic_fetch_add(p, 1, __ATOMIC_SEQ_CST);
}
int main() { return f() > 100 ? 1 : 0; }
