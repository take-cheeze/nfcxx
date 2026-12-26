// Vectors of pointers, views and owners, maps and std::functions, used as they should be: nothing may be reported.
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
int ok1(int n) { std::vector<int *> v; int a = n; v.push_back(&a); { int k = n; v.push_back(&k); *v[1] = 3; } return *v[0]; }
int ok2(int n) { std::vector<int *> v; { int k = n; v.push_back(&k); v.clear(); } int b = 2; v.push_back(&b); return *v[0]; }
int ok3(int n) { std::vector<std::string_view> v; for (int i = 0; i < n; i++) { std::string s(40, 'x'); v.push_back(s); if (v.back()[0] == 'x') n--; } return v.size(); }
int ok4(int n) { std::vector<std::string_view> v; std::vector<std::string> keep; keep.reserve(4); { std::string s(40, 'x'); v.push_back(s); keep.push_back(std::move(s)); } v[0] = keep[0]; return v[0][0] + n; }
int ok5(int n) { std::vector<const char *> v; { std::string s(40, 'x'); v.push_back(s.c_str()); } for (auto &p : v) p = "ab"; return *v[0] + n; }
int ok6(int n) { std::vector<int *> v; int g = n; { int k = n; v.push_back(&k); } std::fill(v.begin(), v.end(), &g); return *v[0]; }
int ok7(int n) { std::vector<int *> v; int g = n; { int k = n; v.push_back(&k); } int **q = v.data(); *q = &g; return *v[0]; }
int ok8(int n) { std::vector<std::unique_ptr<int>> v; v.push_back(std::make_unique<int>(n)); int *p = v[0].get(); std::unique_ptr<int> o = std::move(v[0]); v.clear(); return *p; }
int ok9(int n) { std::vector<std::unique_ptr<int>> v, w; v.push_back(std::make_unique<int>(n)); int *p = v[0].get(); w.swap(v); v.clear(); return *p; }
int ok10(int n) { std::vector<std::unique_ptr<int>> v; v.push_back(std::make_unique<int>(n)); int *p = v[0].release(); v.clear(); n = *p; delete p; return n; }
int ok11(int n) { std::vector<std::unique_ptr<int>> v; for (int i = 0; i < n; i++) { v.push_back(std::make_unique<int>(i)); int *p = v.back().get(); *p += 1; if (i & 1) v.clear(); } for (auto &q : v) n += *q; return n; }
int ok12(int n) { std::map<int, int> m; int &r = m[n]; m.erase(n + 1); n++; m.erase(n); return r + 1; }
int ok13(int n) { std::map<std::string, int> m; std::string s = "a"; int &r = m[s]; s = "b"; m.erase(s); int &q = m["c"]; m.erase("d"); return r + q + n; }
int ok14(int n) { std::map<int, int> m; m[n] = 1; m.erase(n); int &r = m[n]; r = 2; return r; }
int ok15(int n) { std::vector<int> a{n, 2}, b; int *p = a.data(); b.swap(a); n += *p; a = std::move(b); return n + a[0]; }
int ok16(int n) { std::vector<int> a{n, 2}; std::vector<std::vector<int>> all; int *p = a.data(); { std::vector<int> b(std::move(a)); all.push_back(std::move(b)); } return *p; }
int ok17(int n) { std::vector<int *> v; int a = n; if (n > 100) { int k = n; v.push_back(&k); return *v[0]; } v.push_back(&a); return *v[0]; }
std::function<int()> ok18(int n) { return [n] { return n; }; }
int base; std::function<int()> ok19(int &n) { static int k = 1; return [&] { return n + k + base; }; }
int ok20(int n) { std::vector<std::function<int()>> v; int k = n; v.push_back([&k] { return k; }); std::function<int()> f = [&] { return k; }; return v[0]() + f(); }
struct Node { std::vector<Node *> next; int x = 1; };
int ok21(int n) { Node a, b; a.next.push_back(&b); b.next.push_back(&a); std::vector<Node *> todo; todo.push_back(&a); int t = n; while (!todo.empty() && t < 20) { Node *c = todo.back(); todo.pop_back(); t += c->x; for (Node *d : c->next) todo.push_back(d); } return t; }
int ok22(int n) { std::map<std::string, int> m; std::string s = "a long enough key to be on the heap"; int &r = m[std::move(s)]; s = "x"; m.erase(s); return r + 1 + n; }
int main() {
  int q = 1, t = 0;
  t += ok1(2) != 0;
  t += ok2(2) != 0;
  t += ok3(2) != 0;
  t += ok4(2) != 0;
  t += ok5(2) != 0;
  t += ok6(2) != 0;
  t += ok7(2) != 0;
  t += ok8(2) != 0;
  t += ok9(2) != 0;
  t += ok10(2) != 0;
  t += ok11(2) != 0;
  t += ok12(2) != 0;
  t += ok13(2) != 0;
  t += ok14(2) != 0;
  t += ok15(2) != 0;
  t += ok16(2) != 0;
  t += ok17(2) != 0;
  t += ok20(2) != 0;
  t += ok21(2) != 0;
  t += ok22(2) != 0;
  t += ok18(2)() + ok19(q)();
  return t == 24 ? 0 : t;
}
