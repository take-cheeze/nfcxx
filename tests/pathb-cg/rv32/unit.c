/* C for --target=rv32, rv32i: variadic long longs, a struct by value, ILP32's sizes, unsigned char (cross.sh). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
struct s { char c; long long l; short h; };
static int sum(int n, ...) { va_list a; va_start(a, n); long long r = 0; for (int i = 0; i < n; i++) r += va_arg(a, long long) + va_arg(a, int); va_end(a); return (int)r; }
__attribute__((noinline)) struct s make(int x) { struct s v = {'a', 1234567890123LL * x, 7}; return v; }
int main(void) {
  struct s v = make(3); int32_t q = sum(3, 10LL, 1, 20LL, 2, 30LL, 3); double d = 1.5; char b[64];
  snprintf(b, sizeof b, "%d %lld %d %c", (int)q, v.l, v.h, v.c);
  printf("%s %d %zu %zu %zu %d\n", b, (int)(d * v.h * 1000), sizeof(long), sizeof(struct s), strlen(b), (char)-1 < 0);
  return 0;
}
