// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// vector::at throws out_of_range (allocating a message); a catch in the frame reaches the closure.
#include <vector>
struct A { int v = 7; int go(std::vector<int>& vec); };
int A::go(std::vector<int>& vec) {
  auto f = [this]() { return v; };
  try { vec.at(100); } catch (...) { }
  return f();
}
