// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A program class named like a library one (hash, __Del) is not a library type: it is not under std.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <string>

struct hash { void operator()(void* p) const; }; struct A { int v = 7; int go(std::unique_ptr<void, hash>& h); };
int A::go(std::unique_ptr<void, hash>& h) { auto f = [this]() { return v; }; h.reset(); return f(); }
