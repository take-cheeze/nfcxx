// EXIT: 0
// std::istringstream(std::string &&): the stream takes the characters; the string is moved from.
#include <sstream>
#include <string>
static int f() {
  std::string s("12 34");
  std::istringstream is(std::move(s));
  int a = 0;
  is >> a;
  return a;
}
int main() { return f(); }
