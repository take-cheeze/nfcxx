// EXIT: 0
// insert_or_assign of a map and an unordered_map with keys and mapped values the container may keep (scalars, strings).
#include <map>
#include <string>
#include <unordered_map>
static int f(std::map<int, int> &m, std::unordered_map<std::string, std::string> &u, std::map<std::string, int> &ms) {
  m.insert_or_assign(1, 2);
  int k = 3, v = 4;
  m.insert_or_assign(k, v);
  u.insert_or_assign(std::string("a"), std::string("b"));
  ms.insert_or_assign("lit", 5);
  return (int)m.size();
}
int main() {
  std::map<int, int> m;
  std::unordered_map<std::string, std::string> u;
  std::map<std::string, int> ms;
  return f(m, u, ms);
}
