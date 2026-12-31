// EXIT: 1
// DIAG: main: use-after-scope: s
// The hash of a string reads the string: one whose scope ended is still reported.
#include <functional>
#include <string>
int main() {
  const std::string *p;
  {
    std::string s("abc");
    p = &s;
  }
  return std::hash<std::string>()(*p) != 0 ? 0 : 1;
}
