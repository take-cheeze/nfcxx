// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Plain-data library calls (vector<int>, std::string, unique_ptr<int>, std::sort with a closure over this) beside a closure over this are free-free.
#include <cstdio>
#include <vector>
#include <algorithm>
#include <string>
#include <memory>

struct A { std::string s; int k = 2; int go() { auto f = [this]() { return (int)s.size() + k; }; s = "abc"; std::unique_ptr<int> p(new int(3)); int r = f() + *p; p.reset(); return r + f(); } };
int main() { A a; printf("%d\n", a.go()); }
