// EXIT: 1
// DIAG: loan-conflict
// A reference to another element that is still used after the erase conflicts with the container's exclusive loan.
#include <unordered_map>
static int f() {
  std::unordered_map<int, int> m;
  m[1] = 1;
  m[2] = 2;
  int &r = m[1];
  m.erase(m.find(2));
  return r;
}
int main() { return f(); }
