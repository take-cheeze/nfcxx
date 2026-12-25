// The unreachable arm of a guard flag's test is dropped, not the checking: an escaping local in a function that builds
// `new T(by-value string)` is still reported.
// EXIT: 1
// DIAG: return-local-address
// ALL: 1
#include <string>
struct V { int x; };
struct S { V v; std::string name; S(const V &x, std::string n) : v(x), name(std::move(n)) {} };
int *f(const V &v, std::string &n) {
  S *c = new S(v, n);
  int x = c->v.x;
  return &x;
}
