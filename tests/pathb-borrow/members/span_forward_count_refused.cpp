// A callee that writes as far as a count goes (memcpy's destination, memset): a span is read only, so the wrapper has no summary
// and its caller is refused. (Before, `d` was one element that the caller had to have initialized.)
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
#include <cstring>
void copy(char *d, const char *s, unsigned long n) { memcpy(d, s, n); }
void zero(char *d, unsigned long n) { memset(d, 0, n); }
int main() {
  char b[8] = "abcdefg";
  char c[8];
  char one;
  copy(c, b, 8);
  zero(&one, 8);
  return c[0] + one;
}
