// The moved pointer of a span argument passed on to a callee that only reads (memcmp): it points into the rest of the object,
// which the caller of tail_cmp checked as a whole.
// EXIT: 0
// DIAG: ok:
// ALL: 0
#include <cstring>
int tail_cmp(const char *s, unsigned long i) { return memcmp(s + i, "ab", 2); }
int main() {
  char b[8] = "xxab";
  return tail_cmp(b, 2);
}
