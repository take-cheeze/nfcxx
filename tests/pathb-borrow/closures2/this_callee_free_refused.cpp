// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A callee frees this.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>
#include <memory>
#include <algorithm>
struct A { int v = 7; int go(); };
void rel(void* p) { free(p); }
int A::go() { auto f = [this] { return v; }; rel(this); return f(); }
int main() { A* a = (A*)malloc(sizeof(A)); a->v = 7; printf("%d\n", a->go()); }
