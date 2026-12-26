// Reads of an optional that is empty on each way to them.
// ERROR: _Z4nonei: empty-optional: o
// ERROR: _Z5reseti: empty-optional: o
// ERROR: _Z5clearRSt8optionalI1SE: empty-optional: o
// ERROR: _Z6copiedi: empty-optional: p
// ERROR: _Z5movedi: empty-optional: p
// ERROR: _Z6testedSt8optionalIiE: empty-optional: o
// ERROR: _Z6absentRKSt8optionalI1SE: empty-optional: o
// ERROR: _Z6memberi: empty-optional: w
// ERROR: _Z7inverseRKSt8optionalIiE: empty-optional: o
// ERROR: _Z5branci: empty-optional: o
// ERROR: _Z7nullopti: empty-optional: o
#include <optional>
#include <string>
#include <utility>
struct S { int a; std::string s; };
struct W { int k = 1; std::optional<int> o; int l = 2; };
int none(int n) { std::optional<int> o; return *o + n; }
int reset(int n) { std::optional<std::string> o = std::string(n, 'x'); int r = o->size(); o.reset(); return r + o->size(); }
int clear(std::optional<S> &o) { o = std::nullopt; return o->a; }
int copied(int n) { std::optional<std::string> o; auto p = o; return p->size() + n; }
int moved(int n) { std::optional<int> o, p{n}; p = std::move(o); return *p; }
int tested(std::optional<int> o) { if (!o) return *o; return 1; }
int absent(const std::optional<S> &o) { if (o.has_value()) return 1; return o->a; }
int member(int n) { W w; w.k = n; return *w.o; }
int inverse(const std::optional<int> &o) { return o ? 0 : *o; }
int branc(int n) { std::optional<int> o = n; if (n > 2) o.reset(); else o = std::nullopt; return *o; }
int nullopt(int n) { std::optional<int> o = n; if (o == std::nullopt) return *o; return n; }
int main() { return 0; }
