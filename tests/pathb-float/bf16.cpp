// flags: -std=c++17
// std::bfloat16_t where the front end spells it __bf16: C++ before 23, and C (bf16c.c) (run.sh)
#include <stdio.h>
#include <string.h>
__bf16 g = 1.5f;
__bf16 third = 1.0f / 3;
__bf16 a[2] = {2.0f, -0.5f};
struct S { __bf16 x; int n; } s = {3.0f, 4};
__bf16 z;
static __bf16 add(__bf16 p, __bf16 q) { return p + q; }
int main() {
  __bf16 x = 1.5f;
  float f = x;
  unsigned short bits;
  memcpy(&bits, &third, 2);
  __bf16 *p = a;
  S t = s;
  t.x = add(t.x, p[1]);
  z = x * x;
  printf("%g %g %04x %g %g %g %g %d\n", (double)f, (double)g, bits, (double)(p[0] + p[1]), (double)t.x, (double)z, (double)add(x, g), x < g);
  return 0;
}
