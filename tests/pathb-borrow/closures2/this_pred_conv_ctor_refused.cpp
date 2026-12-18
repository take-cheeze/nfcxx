// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// find_if over vector<int> with a const W& parameter: the converting constructor W(int) runs program code.
#include <vector>
#include <algorithm>
struct W { int x; W(int i); };
struct A { int v = 7; int go(std::vector<int>& vec); };
int A::go(std::vector<int>& vec) {
  auto f = [this]() { return v; };
  auto it = std::find_if(vec.begin(), vec.end(), [this](const W& w) { return w.x > v; });
  return f() + (it == vec.end());
}
