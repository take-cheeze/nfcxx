// EXPECT: 42
// A trap in one arm of a conditional whose value is used: the block jumps nowhere, so no phi names it (CLI11 with GCC 16's std::bitset).
#include <stdio.h>
#define NO __attribute__((noinline))
struct bits { unsigned long w[4]; };
static inline int bit(const struct bits *b, unsigned long i) { return i < 256 ? (b->w[i / 64] >> i % 64) & 1 : (__builtin_trap(), 0); }
NO int test(const struct bits *b, unsigned char c, int k) { if (!(k & 1)) return bit(b, c); return k; }
NO int value(int a) { int r = a < 4 ? a : (__builtin_trap(), 0); return r + 1; }
NO double real(int a) { double r = a < 4 ? a : (__builtin_unreachable(), 0.5); return r + 1; }
NO int both(int a) { int r = 7; if (a) { r = a < 0 ? (__builtin_trap(), 1) : (__builtin_trap(), 2); printf("%d", r); } return r; }
NO int loop(int n) { int s = 0; for (int i = 0; i < n; i++) s += i < 100 ? i : (__builtin_trap(), s); return s; }
int main(void) {
  struct bits b = {{2, 0, 4, 0}};
  return test(&b, 1, 0) == 1 && test(&b, 130, 0) == 1 && test(&b, 131, 0) == 0 && value(3) == 4 && real(2) == 3 && both(0) == 7 && loop(10) == 45 ? 42 : 1;
}
