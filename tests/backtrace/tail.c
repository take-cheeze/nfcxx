/* main calls b, which ends in a call of a, which ends in a call of leaf: prints how many frames of the program each capture sees.
   4 with -fno-optimize-sibling-calls; 2 where a and b leave their frames to the tail calls. */
#include "../../lib/backtrace/nfcxx_backtrace.h"
#include <stdio.h>

static volatile int k;
static uintptr_t fast[32], exact[32], in_main;

__attribute__((noinline)) static int leaf(void) {
  uint32_t nfast = nfcxx_backtrace_fast(0, 32, fast), nexact = nfcxx_backtrace_exact(0, 32, exact), i, j;
  for (i = 0; i < nfast && fast[i] - in_main > 256; i++) {}
  for (j = 0; j < nexact && exact[j] - in_main > 256; j++) {}
  printf("fast %u exact %u\n", i + 1, j + 1);
  return k;
}
__attribute__((noinline)) static int a(void) { return leaf(); }
__attribute__((noinline)) static int b(void) { return a(); }
__attribute__((noinline)) static uintptr_t here(void) {
  uintptr_t pc = 0;
  nfcxx_backtrace_exact(1, 1, &pc);
  return pc;
}
int main(void) {
  in_main = here();   /* the call of b returns a little after this one does */
  int r = b();
  return r + k;
}
