// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A const member of std::map<K,int> calls the program's K::operator<, which may free: const members get the same instantiation test.
#include <cstdio>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <set>
#include <algorithm>
#include <optional>
#include <string>

struct A; extern A* gl; struct K { int k; bool operator<(const K& o) const; }; struct A { int v = 7; int go(std::map<K,int>& m); };
int A::go(std::map<K,int>& m) { auto f = [this]() { return v; }; int c = (int)m.count(K{2}); return f() + c; }
