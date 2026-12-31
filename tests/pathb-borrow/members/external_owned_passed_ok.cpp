// An external argument that the body only passes on to callees that do not keep it (a variadic callee's format, through one
// wrapper or two, and beside a strlen of it) is `(passed K shared)`: its callers may pass memory that a place owns, as they may
// to fprintf itself.
// EXIT: 0
// DIAG: (call-effects "_Z4fmt2PKc" (returns unsigned_long (passed 0 shared))
// ALL: 3
#include <cstdio>
#include <cstring>
#include <string>
void fmt(const char *m) { fprintf(stderr, m); }
unsigned long fmt2(const char *m) {
  fmt(m);
  return strlen(m);
}
int main() {
  std::string s("ok\n");
  fmt(s.c_str());
  return (int)fmt2(s.c_str()) - 3;
}
