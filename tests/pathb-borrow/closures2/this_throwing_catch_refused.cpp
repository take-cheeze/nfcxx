// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same through another throwing library member.
#include <map>
struct A { int v = 7; int go(std::map<int,int>& m); };
int A::go(std::map<int,int>& m) {
  auto f = [this]() { return v; };
  try { m.at(5); } catch (...) { }
  return f();
}
