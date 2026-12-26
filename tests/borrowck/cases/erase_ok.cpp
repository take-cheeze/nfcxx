// Iterators of node containers around erase(it), used as they should be: nothing may be reported.
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
int ok1(int n) { std::list<int> l{n, 2, 3}; for (auto it = l.begin(); it != l.end();) { if (*it == n) it = l.erase(it); else ++it; } return l.size(); }
int ok2(int n) { std::set<int> s{n, 1, 2}; for (auto it = s.begin(); it != s.end();) { if (*it & 1) s.erase(it++); else it++; } auto a = s.begin(), b = a; ++b; s.erase(a); a = b; return *a + *b; }
int ok3(int n) { std::map<std::string, int> m; m["a"] = n; m["b"] = 2; auto it = m.find("a"); auto nx = std::next(it); int v = it->second; m.erase(it); it = nx; const auto &k = it->first; return v + it->second + k.size(); }
int ok4(int n) { std::unordered_map<int, int> m; m[n] = 1; for (auto it = m.begin(); it != m.end();) { if (it->second == 1) { it = m.erase(it); continue; } ++it; } auto it = m.find(3); if (it != m.end()) m.erase(it); return m.count(3); }
int ok5(int n) { std::set<int> s{n, 1, 2}; bool done = false; auto it = s.begin(); if (n > 2) { s.erase(it); done = true; } if (!done) ++it; for (auto j = s.begin(); j != s.end(); ++j) if (*j == n) { s.erase(j); break; } return s.size(); }
int ok6(int n) { std::multimap<int, int> m; m.emplace(n, 2); auto r = m.equal_range(n); for (auto it = r.first; it != r.second;) { auto cur = it++; m.erase(cur); } std::unordered_set<int> u{1, 2}; auto e = u.begin(); u.erase(e); e = u.begin(); return *e; }
int ok7(int n) { std::list<int> l{n, 2, 3}; auto it = l.begin(); while (it != l.end()) { auto nx = it; ++nx; if (*it > 1) l.erase(it); it = nx; } it = l.insert(l.end(), 4); l.erase(std::prev(l.end())); l.push_back(1); it = l.begin(); --it; return *l.rbegin(); }
struct Reg { std::map<int, int> m; std::map<int, int>::iterator cur; int drop() { auto it = cur; ++cur; m.erase(it); return cur->second; } void all(int k) { for (auto it = m.begin(); it != m.end();) { auto &e = *it; if (e.second == k) { m.erase(it++); } else { e.second++; ++it; } } } };
int ok8(int n) { Reg r; r.m[n] = 1; r.cur = r.m.begin(); r.all(n); return r.drop(); }
int ok9(int n) { std::list<int> l{n, 2}; std::list<std::list<int>::iterator> its; for (auto i = l.begin(); i != l.end(); ++i) if (*i > 1) its.push_back(i); for (auto i : its) l.erase(i); for (int i = 0; i < n; i++) { auto a = l.begin(); if (*a) { l.erase(a); } a = l.begin(); if (n > 3) continue; ++a; } return l.size(); }
int ok10(int n) { std::set<int> s{n}; auto it = s.find(n); int r = 0; if (it != s.end()) { r = *it; s.erase(it); } else { r = 1; } it = s.find(2); return it == s.end() ? r : *it; }
int main() {
  int t = 0;
  t += ok1(6);
  t += ok2(6);
  t += ok3(6);
  t += ok4(6);
  t += ok5(6);
  t += ok6(6);
  t += ok7(6);
  t += ok8(6);
  t += ok9(6);
  t += ok10(6);
  return t != 0 ? 0 : 1;
}
