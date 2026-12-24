/* The header in C, through nfcc: the fast walk and the unwinder agree on the program's frames. */
#include "../../lib/backtrace/nfcxx_backtrace.h"
#include <stdio.h>

static uintptr_t fast[32], exact[32];
static uint32_t nfast, nexact;
static volatile int sink;

__attribute__((noinline)) static int recurse(int n) {
  int r = 0;
  if (n > 0) {
    r = recurse(n - 1);
  } else {
    nfast = nfcxx_backtrace_fast(0, 32, fast);
    nexact = nfcxx_backtrace_exact(0, 32, exact);
  }
  sink = sink + r;
  return r + 1;
}

int main(void) {
  recurse(9);
  if (nfast < 11 || nexact < 11) return printf("FAIL depth %u %u\n", nfast, nexact), 1;
  for (int i = 1; i < 11; i++)
    if (fast[i] != exact[i]) return printf("FAIL frame %d\n", i), 1;
  puts("ok");
  return 0;
}
