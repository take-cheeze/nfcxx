// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A throwing member inside a try/catch of a frame with a closure over this.
#include <string>
struct A { int v = 7; int go(std::string& s, const std::string& t); };
int A::go(std::string& s, const std::string& t) {
  auto f = [this]() { return v; };
  try { s.compare(100, 1, t); } catch (...) { }
  return f();
}
