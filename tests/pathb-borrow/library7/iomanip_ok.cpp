// EXIT: 0
// The <iomanip> manipulators with an argument store scalars into the stream's ios_base; the ios_base manipulators are library functions
// named in the call, as std::endl is.
#include <iomanip>
#include <iostream>
#include <sstream>
static int f(std::ostream &o) {
  o << std::hex << std::setw(4) << std::setfill('0') << 5 << std::dec << std::fixed << std::setprecision(2) << 1.5;
  o << std::setiosflags(std::ios::left) << std::resetiosflags(std::ios::left) << std::setbase(16) << std::boolalpha << std::left << std::right;
  o << std::uppercase << std::showbase << std::noshowbase << std::endl;
  return 0;
}
static int g(std::istream &i) {
  i >> std::skipws >> std::hex;
  return 0;
}
int main() {
  std::ostringstream os;
  std::istringstream is("1");
  return f(os) + g(is);
}
