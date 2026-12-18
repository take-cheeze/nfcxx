// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A unique_ptr<int> reset while a closure over this is live: another object.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <algorithm>
#include <string>
struct A { int v = 7; int go(std::unique_ptr<int>& u) { auto f = [this] { return v; }; u.reset(); return f(); } };
int main() { A a; auto u = std::make_unique<int>(3); printf("%d\n", a.go(u)); }
