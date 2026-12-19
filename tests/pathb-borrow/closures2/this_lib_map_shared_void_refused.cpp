// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// map<int, shared_ptr<void>>::erase.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::map<int,std::shared_ptr<void>>& m); };
int A::go(std::map<int,std::shared_ptr<void>>& m) { auto f = [this]() { return v; }; m.erase(1); return f(); }
