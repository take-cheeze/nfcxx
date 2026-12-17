// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// erase(end()) and erase(find(missing)) are undefined: the checker cannot prove an iterator is dereferenceable, so erase(iterator) is refused
// (erase(key) is described and is the way to write this).
#include <map>
#include <set>
static int f() {
  std::map<int, int> m;
  m[1] = 1;
  m.erase(m.end());
  std::set<int> s;
  s.insert(1);
  s.erase(s.find(99));
  return (int)(m.size() + s.size());
}
int main() { return f(); }
