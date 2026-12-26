// Optionals that are read only where they may hold a value: nothing may be reported.
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
struct S { int a; std::string s; };
struct Cache { std::optional<std::string> text; std::optional<int> size; int fill(int n) { if (!text) text = std::string(n, 'x'); if (!size.has_value()) size = n; return *size + text->size(); } };
__attribute__((noinline)) static std::optional<int> find(int n) { if (n > 2) return n; return std::nullopt; }
__attribute__((noinline)) static void set(std::optional<int> &o) { o = 4; }
__attribute__((noinline)) static void setp(std::optional<S> *o) { o->emplace(S{3, "set"}); }
__attribute__((noinline)) static bool parse(int n, std::optional<std::string> &out) { if (n < 0) return false; out = "parsed"; return true; }
int ok1(int n) { std::optional<int> o; o = n; return *o; }
int ok2(int n) { std::optional<int> o; if (n > 2) o = n; if (o) return *o; return o ? *o : 1; }
int ok3(int n) { std::optional<S> o; o.emplace(S{n, "x"}); int r = o->a; o.reset(); o = S{2, "y"}; return r + o->a; }
int ok4(int n) { std::optional<int> o; set(o); int r = *o; o = std::nullopt; set(o); return r + *o; }
int ok5(int n) { std::optional<S> o; setp(&o); return o->s.size() + (*o).a; }
int ok6(int n) { std::optional<std::string> o; if (!parse(n, o)) return 0; return o->size(); }
int ok7(int n) { std::optional<int> best; for (int i = 0; i < n; i++) if (!best || *best < i * 7 % 5) best = i * 7 % 5; return *best; }
int ok8(int n) { std::optional<int> o; auto f = [&] { o = n; }; f(); return *o; }
int ok9(int n) { std::optional<int> a, b{n}; a.swap(b); int r = *a; std::swap(a, b); return r + *b; }
int ok10(int n) { std::optional<std::string> a = "abc", b; b = std::move(a); int r = b->size() + a->size(); a = std::nullopt; b = a; return r + b.value_or("zz").size() + (b == std::nullopt); }
int ok11(int n) { auto o = find(n); if (!o) o = 1; int r = *o; if (auto p = find(1); !p) r++; else r += *p; if (o == std::nullopt) return r; return r + *o; }
int ok12(int n) { Cache c; int r = c.fill(n); c.text.reset(); r += c.fill(n); return r + *c.size + c.text->size(); }
int ok13(int n) { std::optional<int *> p; int k = n; p = &k; **p = 7; std::optional<std::optional<int>> oo; oo = std::optional<int>(); *oo = 5; return k + **oo; }
int ok14(int n) { std::optional<int> o; try { o = find(n).value(); } catch (const std::bad_optional_access &) { return 0; } return *o; }
int ok15(int n) { std::optional<int> o; try { return o.value(); } catch (const std::bad_optional_access &) { o = 3; } return *o; }
int ok16(int n) { std::map<int, std::optional<int>> m; std::vector<std::optional<int>> v(3); if (!m[n]) m[n] = n; v[1] = 2; if (!v[0]) v[0] = 1; return *m[n] + *v[1] + *v[0]; }
int ok17(int n) { std::optional<int> o; bool have = false; while (true) { if (have) return *o; o = n; have = true; } }
int ok18(int n) { struct W { std::optional<int> a, b; } w; w.b = n; if (!w.a) return *w.b; std::optional<int> &r = w.a; return *r; }
int ok19(int n) { std::optional<int> o; std::optional<int> &r = o; r = n; int t = *o; o.reset(); std::optional<int> *q = &o; *q = 6; return t + *o; }
int ok20(int n) { std::optional<int> o; switch (n) { case 6: o = 1; break; case 7: o = 2; break; default: return 0; } return *o; }
int ok21(int n) { std::optional<std::string> o; if (!o.has_value()) { o = "a"; o->push_back('b'); } goto end; end: if (n == 0) o.reset(); else return o->size(); return !o; }
int main() {
  int t = 0;
  t += ok1(6) + ok2(6) + ok3(6) + ok4(6) + ok5(6) + ok6(6) + ok7(6) + ok8(6) + ok9(6) + ok10(6) + ok11(6);
  t += ok12(6) + ok13(6) + ok14(6) + ok15(6) + ok16(6) + ok17(6) + ok18(6) + ok19(6) + ok20(6) + ok21(6);
  return t != 0 ? 0 : 1;
}
