// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same for a struct argument.
#include <memory>
// arg struct plain value whose ctor-param ref gets retargeted: S{int v;} arg; T(S& s) { global = &s; }
struct S { int v; };
const S *g;
struct T { int v; T(const S &s) : v(s.v) { g = &s; } };
static void f() { S s{3}; auto p = std::make_shared<T>(s); }
int main() { f(); return g->v; }
