// EXIT: 3
// DIAG: refused:
// optional<std::function>::reset.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::optional<std::function<void()>>& o); };
int A::go(std::optional<std::function<void()>>& o) { auto f = [this]() { return v; }; o.reset(); return f(); }
