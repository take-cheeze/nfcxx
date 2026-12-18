// A `char *` member is one char to the summary: a string or counted read that runs past it (strlen, memcpy of several bytes)
// reaches bytes the caller would not check, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <cstring>
struct S {
  const char *s;
  int n;
  unsigned long len() const { return strlen(s); }
};
int main() {
  char c = 'x';
  S s{&c, 1};
  return (int)s.len();
}
