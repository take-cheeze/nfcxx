// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A function that prints a by-value std::string_view parameter is checked, but gets no summary (the parameter would need a byval-deep mode), so its caller is refused.
#include <sstream>
#include <string_view>
static int print_param(std::ostream &o, std::string_view param) {
  o << param;
  return 0;
}
int main() {
  std::ostringstream os;
  return print_param(os, "p");
}
