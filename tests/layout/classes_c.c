/* Layout dump test, the C side (tests/layout/run.sh): the offsets and sizes the dump prints are checked against gcc's
   offsetof / sizeof / _Alignof for these structures (built with -DLAYOUT_CHECK). */
#include <stddef.h>
#include <stdio.h>

struct S { char c; int i; };
struct T { struct S s; short z; };
struct Arr { int n; double d[3]; unsigned char tail; };

#ifdef LAYOUT_CHECK
#define OFF(T, m) printf("%s.%s %zu\n", #T, #m, offsetof(struct T, m))
#define SZ(T) printf("%s sizeof %zu align %zu\n", #T, sizeof(struct T), _Alignof(struct T))
int main(void) {
  SZ(S); OFF(S, c); OFF(S, i);
  SZ(T); OFF(T, s); OFF(T, z);
  SZ(Arr); OFF(Arr, n); OFF(Arr, d); OFF(Arr, tail);
  return 0;
}
#else
int main(void) { struct T t = {{0, 0}, 0}; struct Arr a = {0, {0, 0, 0}, 0}; (void)t; (void)a; return 0; }
#endif
