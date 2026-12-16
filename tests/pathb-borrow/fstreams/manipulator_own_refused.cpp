// EXIT: 3
// DIAG: refused: manipulator argument must name a library function directly
// A manipulator of the program's own is called with the stream and could keep its address: only a library function named
// in the call (std::endl, std::flush) is accepted.
#include <iostream>
std::ostream *kept;
static std::ostream &mine(std::ostream &o) {
  kept = &o;
  return o;
}
int main() {
  std::cout << mine;
  return 0;
}
