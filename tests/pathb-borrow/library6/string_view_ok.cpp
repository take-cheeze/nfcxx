// EXIT: 0
// The comparisons and searches of a std::string_view read the characters its pointer names and keep nothing.
#include <string>
#include <string_view>
static int f(std::string_view v, std::string_view w) {
  int n = v.compare("x") + v.compare(w) + (int)v.starts_with('1') + (int)v.starts_with(w) + (int)v.ends_with("c");
  n += (int)v.find("a") + (int)v.find('a') + (int)v.find(w) + (int)v.rfind('b') + (int)v.find_first_of("ab") + (int)v.find_last_not_of('c');
  n += (v == w) + (v != "12ab") + (v < w);
  return n;
}
static int g() {
  std::string s("12ab");
  std::string_view v(s);
  return f(v, "ab") + (int)v.find("b", 1, 1);
}
int main() { return g(); }
