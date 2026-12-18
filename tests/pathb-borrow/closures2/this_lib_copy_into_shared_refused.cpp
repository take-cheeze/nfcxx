// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::copy into vector<shared_ptr<void>> destroys the old elements.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <set>
#include <algorithm>
#include <optional>
#include <string>

struct A { int v = 7; int go(std::vector<std::shared_ptr<void>>& d, std::vector<std::shared_ptr<void>>& s); };
int A::go(std::vector<std::shared_ptr<void>>& d, std::vector<std::shared_ptr<void>>& s) { auto f = [this]() { return v; }; std::copy(s.begin(), s.end(), d.begin()); return f(); }
