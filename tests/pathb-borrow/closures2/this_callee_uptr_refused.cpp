// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A callee resets the unique_ptr that owns the object.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; int go(std::unique_ptr<A>& u); };
void kill(std::unique_ptr<A>& u) { u.reset(); }
int A::go(std::unique_ptr<A>& u) { auto f = [this] { return v; }; kill(u); return f(); }
int main() { auto u = std::make_unique<A>(); int r = u->go(u); printf("%d\n", r); }
