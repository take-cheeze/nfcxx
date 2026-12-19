// EXIT: 3
// DIAG: refused: manipulator argument must name a library function directly
// A manipulator of the program's own is code that could keep the stream's address: only a library function named in the call qualifies.
#include <iostream>
#include <sstream>
static std::ios_base *kept;
static std::ios_base &mine(std::ios_base &b) {
  kept = &b;
  return b;
}
static int f(std::ostream &o) {
  o << mine;
  return 0;
}
int main() {
  std::ostringstream os;
  return f(os);
}
