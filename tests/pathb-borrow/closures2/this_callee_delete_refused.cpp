// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A callee deletes this while the caller holds a closure over it.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; void die() { delete this; } int go() { auto f = [this] { return v; }; die(); return f(); } };
int main() { A* a = new A; printf("%d\n", a->go()); }
