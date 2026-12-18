// The helper's result is its first argument, so a result kept past the buffer's scope is an inactive loan (the returned alias of the buffer ended with it).
// EXIT: 1
// DIAG: inactive-loan: &_Z4copyPcPKcm#1
// ALL: 1
#include <cstring>
char *copy(char *d, const char *s, unsigned long n) { return (char *)memcpy(d, s, n); }
int bad() {
  char *r;
  {
    char b[8] = {0};
    r = copy(b, "abc", 4);
  }
  return r[0];
}
int main() { return bad(); }
