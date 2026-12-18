// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// The mapped value is kept by the map: a pointer to a local is refused (as operator[]'s assignment).
#include <map>
static int f() {
  std::map<int, int *> m;
  int x = 1;
  m.insert_or_assign(1, &x);
  return (int)m.size();
}
int main() { return f(); }
