// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// erase(iterator) is not described: the iterator of another container (an erase of b's node from a) cannot be told from a's own.
#include <set>
#include <map>
static int f() {
  std::set<int> a, b;
  a.insert(1);
  b.insert(2);
  auto it = b.begin();
  a.erase(it);
  std::map<int, int> m, n;
  m[1] = 1;
  n[2] = 2;
  m.erase(n.begin());
  return (int)(a.size() + b.size());
}
int main() { return f(); }
