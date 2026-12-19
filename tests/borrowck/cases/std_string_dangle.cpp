// A pointer into a std::string's buffer outlives the string.
#include <string>
int main() {
  const char *p;
  {
    std::string s("abc");
    p = s.c_str();
  }
  return p[0] == 'a' ? 0 : 1;
}
