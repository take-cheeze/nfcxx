/* C99 inline definitions: the calls of an always_inline one need a body (SQLite with -g), the external definition of another unit is the one of all. */
#include <string.h>
typedef unsigned long u64;
__attribute__((always_inline)) inline u64 get(const unsigned char *p);
__attribute__((always_inline)) inline int one(void);
inline int two(void) { return 2; }
u64 use(const unsigned char *p) { return get(p) + (get(p + 1) != 0); }
__attribute__((always_inline)) inline u64 get(const unsigned char *p) { u64 x; memcpy(&x, p, 8); return __builtin_bswap64(x); }
inline int one(void) { return 1; }
int (*other(void))(void);
int main(void) {
  static const unsigned char b[] = {0, 0, 0, 0, 0, 0, 1, 2, 3};
  int (*f)(void) = two;
  return use(b) == 259 && one() == 1 && f() == 2 && other() == f ? 0 : 1;
}
