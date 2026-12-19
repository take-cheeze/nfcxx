// EXIT: 0
// A std::string_view made from a string (the conversion) and from a pointer and a length, shrunk, sliced and read while the
// string lives, and copied back into a string: the view keeps the string's buffer pointer, modeled as an iterator is.
#include <string>
#include <string_view>
static int len(std::string_view v) { return (int)v.size() + (v.empty() ? 0 : 1); }
static std::string copy(std::string_view v) { return std::string(v); }
static int f(const std::string &s) {
  std::string_view v = s;
  std::string_view w(s.c_str(), 2);
  v.remove_prefix(1);
  return len(v) + (int)v.size() + (int)w.size() + (int)v.substr(1, 1).size() + (v[0] == 'b') + (w.data() != nullptr);
}
int main() {
  std::string s("abc");
  return f(s) + len(s) + (int)copy(s).size() > 100 ? 1 : 0;
}
