// An iterator, or a reference to the element, used after erase(it).
// ERROR: _Z4bad1i: use-after-free: it
// ERROR: _Z4bad2i: use-after-free: it
// ERROR: _Z4bad3i: use-after-free: it
// ERROR: _Z4bad4i: use-after-free: it
// ERROR: _Z4bad5i: double-free: it
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
int bad1(int n) { std::unordered_map<int, int> m; m[n] = 1; auto it = m.find(n); m.erase(it); return it->second; }
int bad2(int n) { std::list<int> l; l.push_back(n); auto it = l.begin(); int &s = *it; l.erase(it); return s + n; }
int bad3(int n) { std::map<int, int> m; m[n] = 1; for (auto it = m.begin(); it != m.end(); ++it) { if (it->second == 1) m.erase(it); } return m.size(); }
int bad4(int n) { std::set<int> m{n}; for (auto it = m.cbegin(); it != m.cend(); it++) { if (*it == 1) { m.erase(it); continue; } n++; } return m.size() + n; }
int bad5(int n) { std::list<int> l{n, 2}; auto it = l.begin(); l.erase(it); l.erase(it); return l.size(); }
int main() { return 0; }
