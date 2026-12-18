// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// vector<shared_ptr<void>>::pop_back: shared_ptr hides its deleter.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::vector<std::shared_ptr<void>>& h); };
int A::go(std::vector<std::shared_ptr<void>>& h) { auto f = [this]() { return v; }; h.pop_back(); return f(); }
