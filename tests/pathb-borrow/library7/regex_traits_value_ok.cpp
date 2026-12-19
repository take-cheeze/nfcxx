// EXIT: 0
// std::regex_traits<char>::value parses a digit with `istringstream is(s); is >> std::hex >> __v;`: its body reads __v only when the stream did not
// fail, which the checker cannot express, so the function is described by a contract (it touches nothing but its scalar arguments).
#include <regex>
static int f(char c, int radix) {
  std::regex_traits<char> t;
  return (int)t.value(c, radix);
}
int main(int argc, char **) { return f('7', argc); }
