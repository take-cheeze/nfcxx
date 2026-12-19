// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// [&] naming a member captures this implicitly; a callee deletes it.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
struct A { int v = 7; void die() { delete this; } int go() { auto f = [&]() { return v; }; die(); return f(); } };
int main() { A* a = new A; printf("%d\n", a->go()); }
