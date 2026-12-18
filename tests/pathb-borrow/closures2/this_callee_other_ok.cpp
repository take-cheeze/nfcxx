// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Callees and library calls that free or grow other objects (a unique_ptr<int>, a vector<int>) while a closure over this is live.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <algorithm>
#include <string>
struct A { int v = 7; int go(std::vector<int>& o) { auto f = [this] { return v; }; o.push_back(1); return f(); } };
int main() { A a; std::vector<int> o; printf("%d\n", a.go(o)); }
