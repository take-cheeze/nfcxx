// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The delete is two calls down.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; void die() { delete this; } void mid() { die(); } int go() { auto f = [this] { return v; }; mid(); return f(); } };
int main() { A* a = new A; printf("%d\n", a->go()); }
