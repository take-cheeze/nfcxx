// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A callee clears the vector of unique_ptr that owns the object.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; int go(std::vector<std::unique_ptr<A>>& u); };
void kill(std::vector<std::unique_ptr<A>>& u) { u.clear(); }
int A::go(std::vector<std::unique_ptr<A>>& u) { auto f = [this] { return v; }; kill(u); return f(); }
int main() { std::vector<std::unique_ptr<A>> u; u.push_back(std::make_unique<A>()); int r = u[0]->go(u); printf("%d\n", r); }
