// EXIT: 0
// DIAG: ok: local lifetime checks passed
// First-party functions over map and set parameters, string keys and values, explicit iterator loops, a postfix
// increment, a const_iterator and find/insert/emplace/try_emplace/lower_bound through references.
#include <map>
#include <set>
#include <string>
static int lookup(const std::map<std::string, int> &m, const std::string &k) {
  auto it = m.find(k);
  return it == m.end() ? -1 : it->second;
}
static void bump(std::map<std::string, int> &m, const std::string &k) {
  auto it = m.find(k);
  if (it != m.end()) it->second++;
  else m.insert({k, 1});
}
static int sum(const std::map<int, int> &m) {
  int t = 0;
  for (std::map<int, int>::const_iterator it = m.begin(); it != m.end(); ++it) t += it->second;
  for (auto it = m.cbegin(); it != m.cend(); it++) t += (*it).first;
  for (const auto &kv : m) t += kv.first;
  return t;
}
static bool has(const std::set<int> &s, int v) { return s.find(v) != s.end(); }
int main() {
  std::map<std::string, int> m;
  bump(m, "a");
  bump(m, "a");
  m.emplace(std::string("b"), 2);
  m.try_emplace(std::string("c"), 3);
  std::map<int, int> n;
  n.emplace(1, 2);
  n.try_emplace(5, 6);
  auto lb = n.lower_bound(2);
  int t = lookup(m, "a") + (lb != n.end() ? lb->first : 0);
  t += sum(n);
  std::set<int> s;
  s.insert(3);
  s.emplace(4);
  for (int v : s) t += v;
  if (has(s, 3)) t++;
  return t > 0 ? 0 : 1;
}
