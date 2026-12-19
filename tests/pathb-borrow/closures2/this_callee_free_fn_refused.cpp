// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A first-party function that deletes the pointer it is given.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; int go(); };
void kill(A* a) { delete a; }
int A::go() { auto f = [this] { return v; }; kill(this); return f(); }
int main() { A* a = new A; printf("%d\n", a->go()); }
