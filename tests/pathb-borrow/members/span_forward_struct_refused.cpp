// The bytes of a struct argument, passed on as a span or with a count: the caller may have an array of S there, of which the
// summary names one, so the wrappers have no summary (a span is of a scalar). `b[1..3]` are not initialized here.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
#include <cstring>
unsigned hash_bytes(const char *s, unsigned long n) {
  unsigned h = 0;
  for (unsigned long i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
  return h;
}
struct S { int a; int b; };
unsigned hash(const S *s, unsigned long n) { return hash_bytes((const char *)s, n * sizeof(S)); }
int main() {
  S b[4];
  b[0].a = 1;
  b[0].b = 2;
  return (int)hash(b, 4);
}
