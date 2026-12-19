// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A callback that deletes the pointer it is given.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>
#include <memory>
#include <algorithm>
struct A { int v = 7; template<class F> int go(F cb) { auto f = [this] { return v; }; cb(this); return f(); } };
int main() { A* a = new A; printf("%d\n", a->go([](A* p) { delete p; })); }
