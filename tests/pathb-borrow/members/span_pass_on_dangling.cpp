// The same with a buffer whose scope has ended: reported at the call.
// EXIT: 1
// DIAG: use-after-scope: b
// ALL: 1
#include <cstring>
int tail_cmp(const char *s, unsigned long i) { return memcmp(s + i, "ab", 2); }
int main() {
  const char *p;
  {
    char b[8] = "xxab";
    p = b;
  }
  return tail_cmp(p, 2);
}
