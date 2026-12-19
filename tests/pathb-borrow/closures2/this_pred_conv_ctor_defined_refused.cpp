// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same with the converting constructor defined in the unit.
#include <vector>
#include <algorithm>
extern "C" void free(void*);
struct W { int x; W(int i) : x(i) { int* p = new int(i); delete p; } };
struct A { int v = 7; int go(std::vector<int>& vec); };
int A::go(std::vector<int>& vec) {
  auto f = [this]() { return v; };
  auto it = std::find_if(vec.begin(), vec.end(), [this](const W& w) { return w.x > v; });
  return f() + (it == vec.end());
}
