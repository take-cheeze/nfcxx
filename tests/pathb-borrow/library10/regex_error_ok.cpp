// EXIT: 0
// <regex>'s thrower takes the error code and does not return: the code after it is not reached.
#include <stdexcept>
#include <bits/regex_error.h>
int checked(int depth) {
  if (depth > 100) std::__throw_regex_error(std::regex_constants::error_complexity);
  return depth;
}
int main() { return checked(1) - 1; }
