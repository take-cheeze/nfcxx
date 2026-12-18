// EXIT: 1
// DIAG: inactive-loan
// The view's string ended before the view was printed.
#include <sstream>
#include <string>
#include <string_view>
static int f(std::ostream &o) {
  std::string_view v;
  {
    std::string s("abc");
    v = std::string_view(s);
  }
  o << v;
  return 0;
}
int main() {
  std::ostringstream os;
  return f(os);
}
