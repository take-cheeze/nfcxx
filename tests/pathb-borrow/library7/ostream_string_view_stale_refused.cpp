// EXIT: 1
// DIAG: loan-conflict
// The view points into the string, which was appended to after the view was made.
#include <sstream>
#include <string>
#include <string_view>
static int f(std::ostream &o) {
  std::string s("abc");
  std::string_view v(s);
  s += "d";
  o << v;
  return 0;
}
int main() {
  std::ostringstream os;
  return f(os);
}
