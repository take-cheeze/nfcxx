// EXPECT: 42
// A constexpr local's string literal read in a lambda of the same inline function (here a template): EDG numbers a
// string literal in the function that scans it, and the gcc backend's C named the folded "E" like the lambda's own
// first literal (two `_ZZZ1fIiEivENKUlvE_clEvEs` objects; 3rd/edg lower_il.c get_variable_for_string_constant).
#include <cstring>
template <class T> int f() {
  static constexpr const char *n = "E";
  auto l = [&] {
    const char *a = n, *b = "xyz", *c = "E";
    return int(std::strlen(a) + std::strlen(b)) * 10 + (std::strcmp(a, "E") == 0) + (std::strcmp(c, a) == 0);
  };
  return l();
}
int main() { return f<int>(); }
