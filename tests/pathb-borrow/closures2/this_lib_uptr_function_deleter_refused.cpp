// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// unique_ptr<void, std::function<void(void*)>>::reset.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::unique_ptr<void, std::function<void(void*)>>& u); };
int A::go(std::unique_ptr<void, std::function<void(void*)>>& u) { auto f = [this]() { return v; }; u.reset(); return f(); }
