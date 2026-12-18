// EXIT: 3
// DIAG: refused: manipulator argument must name a library function directly
// A manipulator of the program's own could keep the stream: still refused.
#include <istream>
#include <sstream>
std::istream &mine(std::istream &s) { return s; }
static int f() {
  std::istringstream is("x");
  is >> mine;
  return 0;
}
int main() { return f(); }
