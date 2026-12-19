// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// unique_ptr<void, Deleter> reset with a program functor as the deleter.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct __Del { void operator()(void* p) const; }; struct A { int v = 7; int go(std::vector<std::unique_ptr<void, __Del>>& h); };
int A::go(std::vector<std::unique_ptr<void, __Del>>& h) { auto f = [this]() { return v; }; h.clear(); return f(); }
