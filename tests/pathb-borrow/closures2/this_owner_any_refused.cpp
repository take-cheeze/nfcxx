// EXIT: 3
// DIAG: refused:
// A std::any that holds the object, reset while a closure over this is live.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <any>
#include <string>
#include <utility>

struct A { int v = 7; int go(std::any& s) { auto f = [this]() { return v; }; s.reset(); return f(); } };
int main() { std::any s = A(); A* a = std::any_cast<A>(&s); printf("%d\n", a->go(s)); }
