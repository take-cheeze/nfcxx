// EXIT: 1
// DIAG: loan-conflict
// insert_or_assign writes the map: a reference to a mapped value that is used afterwards conflicts.
#include <map>
static int f() {
  std::map<int, int> m;
  m[1] = 1;
  int &r = m[1];
  m.insert_or_assign(2, 2);
  return r;
}
int main() { return f(); }
