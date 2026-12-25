// A freestanding runtime for 32-bit Linux programs: start and exit, the few functions of libc.h, and libgcc's divisions of 64-bit integers.
#include <stdarg.h>
#include "libc.h"
typedef unsigned long long u64;
typedef long long i64;
void *stdout;
int main(void);

static int sys(int n, int a, int b, int c) {
  int r;
  __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
  return r;
}
static char out[4096];
static int len;
int fflush(void *f) {
  sys(4, 1, (int)out, len);
  return len = 0;
}
static void put(char c) {
  if (len == sizeof out) fflush(0);
  out[len++] = c;
}
static void text(const char *s) {
  while (*s) put(*s++);
}
int puts(const char *s) {
  text(s), put('\n');
  return 0;
}

static u64 divide(u64 a, u64 b, u64 *rest) {
  u64 q = 0, r = 0;
  for (int i = 63; i >= 0; i--) {
    int top = r >> 63;
    r = r << 1 | (a >> i & 1);
    if (top || r >= b) r -= b, q |= 1ull << i;
  }
  *rest = r;
  return q;
}
u64 __udivdi3(u64 a, u64 b) {
  u64 r;
  return divide(a, b, &r);
}
u64 __umoddi3(u64 a, u64 b) {
  u64 r;
  divide(a, b, &r);
  return r;
}
i64 __divdi3(i64 a, i64 b) {
  u64 r, q = divide(a < 0 ? -(u64)a : a, b < 0 ? -(u64)b : b, &r);
  return (a < 0) != (b < 0) ? -q : q;
}
i64 __moddi3(i64 a, i64 b) {
  u64 r;
  divide(a < 0 ? -(u64)a : a, b < 0 ? -(u64)b : b, &r);
  return a < 0 ? -r : r;
}

int printf(const char *f, ...) {   // %s, %d, %llx, %lld
  va_list ap;
  va_start(ap, f);
  for (; *f; f++) {
    if (*f != '%') {
      put(*f);
      continue;
    }
    int wide = 0;
    while (*++f == 'l') wide++;
    if (*f == 's') {
      text(va_arg(ap, const char *));
      continue;
    }
    i64 v = wide > 1 ? va_arg(ap, i64) : va_arg(ap, int);
    u64 u = v, r;
    int base = *f == 'x' ? 16 : 10;
    if (base == 16 && wide < 2) u = (unsigned)u;
    if (base == 10 && v < 0) put('-'), u = -u;
    char b[24], *p = b + 23;
    *p = 0;
    do u = divide(u, base, &r), *--p = "0123456789abcdef"[r];
    while (u);
    text(p);
  }
  va_end(ap);
  return 0;
}
void *memset(void *d, int c, size_t n) {
  for (char *p = d; n--;) *p++ = c;
  return d;
}
void *memcpy(void *d, const void *s, size_t n) {
  for (char *p = d; n--;) *p++ = *(const char *)s, s = (const char *)s + 1;
  return d;
}

__asm__(".globl _start\n_start:\n\txorl %ebp, %ebp\n\tandl $-16, %esp\n\tcall start\n");
__attribute__((used)) static void start(void) {
  int r = main();
  fflush(0);
  sys(1, r, 0, 0);
  for (;;) ;
}
