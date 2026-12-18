// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// unique_ptr<void, void(*)(void*)> reset: a function-pointer deleter is not plain.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::vector<std::unique_ptr<void, void(*)(void*)>>& h); };
int A::go(std::vector<std::unique_ptr<void, void(*)(void*)>>& h) { auto f = [this]() { return v; }; h.clear(); return f(); }
