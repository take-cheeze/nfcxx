// EXIT: 0
// erase(iterator) of the associative containers takes the container exclusively and the position by value; the usual erase loop checks.
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
static int f() {
  std::map<int, int> m;
  m[1] = 1;
  m[2] = 2;
  for (auto it = m.begin(); it != m.end();) {
    if (it->first == 1) it = m.erase(it); else ++it;
  }
  std::set<int> s;
  s.insert(1);
  s.erase(s.find(1));
  std::unordered_map<int, int> um;
  um[3] = 3;
  um.erase(um.find(3));
  std::unordered_set<int> us;
  us.insert(4);
  us.erase(us.begin());
  const auto c = m.cbegin();
  if (c != m.cend()) m.erase(c);
  return (int)(m.size() + s.size() + um.size() + us.size());
}
int main() { return f(); }
