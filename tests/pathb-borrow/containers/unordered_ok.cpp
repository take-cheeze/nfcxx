// EXIT: 0
// DIAG: ok: local lifetime checks passed
// std::unordered_map and std::unordered_set: find, insert, emplace, try_emplace, iteration, count, erase by key.
#include <string>
#include <unordered_map>
#include <unordered_set>
static int look(const std::unordered_map<std::string, int> &m, const std::string &k) {
  auto it = m.find(k);
  return it == m.end() ? -1 : it->second;
}
int main() {
  std::unordered_map<int, int> m;
  m[1] = 2;
  m.insert({2, 3});
  m.emplace(3, 4);
  m.try_emplace(4, 5);
  int t = 0;
  auto it = m.find(2);
  if (it != m.end()) t += it->second;
  for (auto &kv : m) t += kv.second;
  m.erase(1);
  std::unordered_map<std::string, int> names;
  names[std::string("a")] = 1;
  t += look(names, std::string("a"));
  std::unordered_set<int> s;
  s.insert(3);
  s.emplace(4);
  t += s.find(3) != s.end();
  for (int v : s) t += v;
  s.clear();
  return t > 0 ? 0 : 1;
}
