// The rounding functions of lib/cuda/cpu/nfcxx_kernel.h that do without the library, against the library: floor, ceil, trunc and
// rint of floats (a sample of every 251st float and the floats around each power of two; `all` as the argument: every float).
#include "nfcxx_kernel.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static u32 bits(f32 x) { u32 u; memcpy(&u, &x, 4); return u; }
static f32 flt(u32 u) { f32 x; memcpy(&x, &u, 4); return x; }
static int same(f32 a, f32 b) { return bits(a) == bits(b) || (a != a && b != b); }
static u64 bad;
static void one(u32 u) {
  const f32 x = flt(u);
  if (!same(nfc_floorf(0, x), floorf(x)) || !same(nfc_ceilf(0, x), ceilf(x)) || !same(nfc_truncf(0, x), truncf(x)) || !same(nfc_rintf(0, x), rintf(x))) {
    if (bad++ < 10) printf("FAIL %08x: floor %08x %08x ceil %08x %08x trunc %08x %08x rint %08x %08x\n", u, bits(nfc_floorf(0, x)), bits(floorf(x)),
                           bits(nfc_ceilf(0, x)), bits(ceilf(x)), bits(nfc_truncf(0, x)), bits(truncf(x)), bits(nfc_rintf(0, x)), bits(rintf(x)));
  }
}
int main(int argc, char **argv) {
  const int all = argc > 1 && !strcmp(argv[1], "all");
  if (all) { u32 u = 0; do one(u); while (++u); }
  else {
    for (u64 u = 0; u < 0x100000000ull; u += 251) one((u32)u);
    for (u32 e = 0; e < 256; e++) for (u32 s = 0; s < 2; s++) for (i32 d = -64; d <= 64; d++) one((s << 31 | e << 23) + (u32)d);
  }
  if (bad) { printf("FAIL rounding: %llu differences\n", (unsigned long long)bad); return 1; }
  printf("ok rounding\n");
  return 0;
}
