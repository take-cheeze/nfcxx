// EXIT: 0
// DIAG: ok: local lifetime checks passed
// std::map members first-party code calls, all within one function: checked, not refused.
#include <map>
int main() {
  std::map<int, int> m;
  m[1] = 10;
  m.insert({2, 20});
  m.emplace(3, 30);
  int t = 0;
  auto it = m.find(2);
  if (it != m.end()) t += it->second;
  t += m.at(3) + m.count(1) + (int)m.size() + (m.empty() ? 1 : 0);
  for (auto &kv : m) t += kv.second;
  m.erase(1);
  m.clear();
  return t > 0 ? 0 : 1;
}
