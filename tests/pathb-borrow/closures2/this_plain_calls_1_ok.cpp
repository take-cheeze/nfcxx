// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Plain-data library calls (vector<int>, std::string, unique_ptr<int>, std::sort with a closure over this) beside a closure over this are free-free.
#include <cstdio>
#include <vector>
#include <algorithm>
#include <string>
#include <memory>

struct A { std::vector<int> xs; int k = 2; int go() { auto f = [this](int x) { return x * k; }; xs.push_back(1); xs.push_back(2); int s = 0; for (int x : xs) s += f(x); std::sort(xs.begin(), xs.end(), [this](int a, int b) { return a * k < b * k; }); return s; } };
int main() { A a; printf("%d\n", a.go()); }
