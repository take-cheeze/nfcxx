// EXIT: 0
// The inserter of a std::string_view reads the characters the view's pointer names and keeps nothing.
#include <sstream>
#include <string>
#include <string_view>
static int f(std::ostream &o, std::string_view param) {
  std::string s("abc");
  o << std::string_view(s) << std::string_view("lit") << param << std::string_view(s.data() + 1, 2);
  return (int)s.size();
}
int main() {
  std::ostringstream os;
  return f(os, "p");
}
