// Objects that keep a pointer to something that ends before they do.
// ERROR: _Z4viewi: loan-conflict
// ERROR: _Z4pairi: inactive-loan
// ERROR: _Z5ilisti: inactive-loan
// ERROR: _Z5spansi: inactive-loan
// ERROR: _Z7spantmpi: loan-conflict
// ERROR: _Z6optptri: return-local-address: k
// ERROR: _Z6optrefi: use-after-drop
// ERROR: _Z6eitheri: use-after-drop
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
struct H { std::string_view v; H(std::string_view s) : v(s) {} };
int view(int n) { H h{std::string(n, 'x')}; return h.v[0]; }
int pair(int n) { std::pair<const int &, int> p(n + 1, 2); return p.first; }
struct S { std::initializer_list<int> l; S(std::initializer_list<int> i) : l(i) {} };
int ilist(int n) { S s({n, 1, 2}); return *s.l.begin(); }
int spans(int n) { std::span<const int> s; { std::vector<int> v(4, n); s = v; } return s[0]; }
int spantmp(int n) { std::span<const int> s = std::span<const int>(std::vector<int>(4, n)); return s[0]; }
std::optional<int *> optptr(int n) { int k = n; return &k; }
static std::optional<std::string> mk(int n) { return std::string(n, 'x'); }
int optref(int n) { const std::string &r = *mk(n); return r[0]; }
static const std::string &longer(const std::string &a, const std::string &b) { return a.size() > b.size() ? a : b; }
int either(int n) { std::string a(3, 'a'); const std::string &r = longer(a, std::string(n, 'x')); return r[0]; }
int main() { return 0; }
