// std::string_view(const char *) reads its argument up to the terminator and keeps the pointer: a string in a local buffer, a
// literal, and a wrapper's argument (a span).
// EXIT: 0
// DIAG: (call-effects "_Z4sizePKc" (returns int) (nothrow) (noescape) (closed) (args (span char)))
// ALL: 3
#include <string_view>
int size(const char *s) {
  std::string_view v(s);
  return (int)v.size();
}
int main() {
  char b[8] = "abc";
  std::string_view v(b);
  std::string_view w("lit");
  return (int)v.size() + (int)w.size() + size(b) - 9;
}
