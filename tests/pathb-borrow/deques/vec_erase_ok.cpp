// EXIT: 0
// DIAG: ok: local lifetime checks passed
// erase, insert and the other vector members that move elements: each takes the vector exclusively and ends the
// iterators it was given. The iterator it returns is valid.
#include <string>
#include <vector>
int main() {
  std::vector<int> v(4, 7);
  std::vector<int> w(v);
  w = v;
  w.assign(3, 1);
  w.resize(6, 2);
  v.insert(v.begin(), 5);
  v.erase(v.begin());
  v.erase(v.begin() + 2, v.end());
  for (auto it = v.begin(); it != v.end();) {
    if (*it == 7) it = v.erase(it); else ++it;
  }
  auto n = v.insert(v.end(), 4);
  int t = *n;
  std::vector<std::string> s(2, "x");
  std::vector<std::string> u(s);
  u = std::move(s);
  u.insert(u.begin(), std::string("y"));
  u.erase(u.begin());
  return t == 4 ? 0 : 1;
}
