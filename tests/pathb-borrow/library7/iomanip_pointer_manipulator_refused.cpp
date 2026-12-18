// EXIT: 3
// DIAG: refused: manipulator argument must name a library function directly
// A function pointer held in a variable is not a library function named in the call.
#include <iostream>
#include <sstream>
static int f(std::ostream &o, std::ios_base &(*pf)(std::ios_base &)) {
  o << pf;
  return 0;
}
int main() {
  std::ostringstream os;
  return f(os, std::hex);
}
