// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function over this and a callee that deletes it.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; void die() { delete this; } int go() { std::function<int()> f = [this] { return v; }; die(); return f(); } };
int main() { A* a = new A; printf("%d\n", a->go()); }
