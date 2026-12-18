// memcpy returns its destination: returned from a helper, it is the pointer the helper was given.
// EXIT: 0
// DIAG: ok:
// ALL: 0
#include <cstring>
char *copy(char *d, const char *s, unsigned long n) { return (char *)memcpy(d, s, n); }
int main() {
  char b[8] = {0};
  char *r = copy(b, "abc", 4);
  return r[0] - 'a';
}
