// EXIT: 0
// The inserter of a std::string_view reads the characters the view's pointer names and keeps nothing. `print_param` takes the view by value
// (its pointer is external memory in a function checked on its own); a by-value view that is read through has no summary mode, so a caller of
// such a function is refused (the function itself is checked here, and main does not call it).
#include <sstream>
#include <string>
#include <string_view>
int print_param(std::ostream &o, std::string_view param) {
  o << param;
  return 0;
}
static int f(std::ostream &o) {
  std::string s("abc");
  o << std::string_view(s) << std::string_view("lit") << std::string_view(s.data() + 1, 2);
  return (int)s.size();
}
int main() {
  std::ostringstream os;
  return f(os);
}
