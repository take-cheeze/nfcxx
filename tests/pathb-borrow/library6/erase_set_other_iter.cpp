// EXIT: 1
// DIAG: loan-conflict
// Another live iterator of the set conflicts with the erase.
#include <set>
static int f() {
  std::set<int> s;
  s.insert(1);
  s.insert(2);
  auto keep = s.begin();
  auto e = s.find(2);
  s.erase(e);
  return *keep;
}
int main() { return f(); }
