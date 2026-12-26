// What the elements of a vector point to, a map's element erased by its key, and a std::function that refers to locals.
// ERROR: _Z6pointsi: use-after-scope: k
// ERROR: _Z5viewsi: use-after-scope: s
// ERROR: _Z7emplacei: use-after-scope: s
// ERROR: _Z5charsi: use-after-scope: s
// ERROR: _Z5roundi: use-after-scope: k
// ERROR: _Z6ownersi: use-after-free: v
// ERROR: _Z4keepi: use-after-free: v
// ERROR: _Z5erasei: use-after-free: m
// ERROR: _Z6erase5i: use-after-free: m
// ERROR: _Z4swapi: use-after-free: a
// ERROR: _Z5movedi: use-after-free: a
// ERROR: _Z6lambdai: return-local-address: k
// ERROR: _Z7lambda2i: return-local-address: v
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
int points(int n) { std::vector<int *> v; { int k = n; v.push_back(&k); } return *v[0]; }
int views(int n) { std::vector<std::string_view> v; for (int i = 0; i < n; i++) { std::string s(40, 'x'); v.push_back(s); } int t = 0; for (auto x : v) t += x[0]; return t; }
int emplace(int n) { std::vector<std::string_view> v; { std::string s(40, 'x'); v.emplace_back(s); } int t = n; for (const auto &x : v) t += x.front(); return t; }
int chars(int n) { std::vector<const char *> v; { std::string s(40, 'x'); v.push_back(s.c_str()); std::string_view w = s; v.push_back(w.substr(1).data()); } return *v.back() + n; }
int round(int n) { std::vector<int *> v; for (int i = 0; i < n; i++) { int k = i; v.push_back(&k); } int s = 0; for (int *p : v) s += *p; return s; }
int owners(int n) { std::vector<std::unique_ptr<int>> v; v.push_back(std::make_unique<int>(n)); int *p = v[0].get(); v.clear(); return *p; }
int keep(int n) { int *p; { std::vector<std::unique_ptr<int>> v; v.push_back(std::make_unique<int>(n)); p = v.back().get(); } return *p; }
int erase(int n) { std::map<int, int> m; int &r = m[n]; m.erase(n); return r; }
int erase5(int n) { std::map<int, int> m; int &r = m[5]; r = n; m.erase(5); return r; }
int swap(int n) { std::vector<int> a{n, 2}; int *p = a.data(); { std::vector<int> b; b.swap(a); } return *p; }
int moved(int n) { std::vector<int> a{n, 2}; int *p = &a[1]; { std::vector<int> b(std::move(a)); } return *p; }
std::function<int()> lambda(int n) { int k = n; return [&k] { return k; }; }
std::function<int(int)> lambda2(int n) { std::vector<int> v(n); return [&](int i) { return v[i]; }; }
int main() { return 0; }
