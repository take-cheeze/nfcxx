// Valid uses of braced lists and of temporaries with constant parts: no array or temporary ends too early (tests/borrowck/run.sh).
#include <algorithm>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <vector>
struct P { int a, b; };
struct H { std::vector<int> v; std::string s; H(int n) : v{n, 2}, s("x") {} };
static int sum(std::initializer_list<int> l) { int s = 0; for (int x : l) s += x; return s; }
static int psum(std::initializer_list<P> l, int k) { int s = k; for (const P &x : l) s += x.a; return s; }
int a1(int n) { return std::max({n, 2, 3}) + std::min({n, 1}); }
int a2(int n) { std::vector<int> v{n, 2}; v = {n, 4}; v.insert(v.end(), {n, 5}); v.assign({n, 6}); return v[0]; }
int a3(int n) { std::vector<std::string> v{"a", "b"}; std::set<int> s{n, 1}; std::map<int, int> m{{n, 1}, {2, 3}}; return (int)(v.size() + s.size() + m.size()); }
int a4(int n) { return sum({n, 2}) + (n ? sum({n, 1}) : sum({3, 4})) + psum({{n, 1}, {2, 3}}, n); }
int a5(int n) { int s = 0; for (int i = 0; i < 3; i++) { auto l = {i, 2}; auto m = l; s += sum(m); for (const P &p : {P{n, 1}, P{2, i}}) s += p.b; if (sum({i, 1}) > 2 && sum({i, 2}) < 9) s++; } return s; }
int a6(int n) { std::initializer_list<int> l; if (n) { l = {}; } else l = {}; return sum(l); }
int a7(int n) { const P &p = n ? P{n, 1} : P{2, n}; const P q = P{n, 3}; P r[] = {{n, 1}, {2, n}}; return p.a + q.b + r[1].b; }
P a8(int n) { return P{n, 1}; }
int a9(int n) { const int &r = P{n, 1}.a; int x = P{n, 2}.b + a8(n).a; switch (P{n, 1}.b) { case 1: x += r; } return x; }
H b1(int n) { return H{n}; }
std::vector<int> b2(int n) { return {n, 2}; }
int b3(std::initializer_list<int> l) { std::vector<int> v(l); std::vector<int> w = l; return v[0] + w[0] + sum(l); }
struct Q { std::initializer_list<int> l; int k; };
int b4(int n) { Q q{{n, 2}, 3}; return sum(q.l) + q.k; }
int b5(int n) { static const std::initializer_list<int> l = {1, 2}; auto f = [&](std::initializer_list<int> z) { return sum(z) + n; }; return f({n, 1}) + sum(l); }
int main() { return a1(1) + a2(1) + a3(1) + a4(1) + a5(1) + a6(1) + a7(1) + a9(1) + (int)b1(1).v.size() + (int)b2(2).size() + b3({1, 2}) + b4(1) + b5(1) > 0 ? 0 : 1; }
