// ns per capture of a stack about 20 frames deep: the fast walk, the unwinder, glibc's backtrace(). By hand; not a test.
#include "../../lib/backtrace/nfcxx_backtrace.h"
#include <cstdio>
#include <ctime>
#include <execinfo.h>

static volatile unsigned sink;
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

static void run() {
  uintptr_t out[64];
  unsigned depth = 0;
  for (int pass = 0; pass < 3; pass++) {
    double t = now();
    for (int i = 0; i < 2000000; i++) sink = depth = nfcxx_backtrace_fast(0, 64, out);
    std::printf("fast       %8.1f ns  %u frames\n", (now() - t) / 2000000, depth);
    t = now();
    for (int i = 0; i < 50000; i++) sink = depth = nfcxx_backtrace_exact(0, 64, out);
    std::printf("exact      %8.1f ns  %u frames\n", (now() - t) / 50000, depth);
    t = now();
    for (int i = 0; i < 50000; i++) sink = depth = backtrace((void **)out, 64);
    std::printf("backtrace  %8.1f ns  %u frames\n", (now() - t) / 50000, depth);
  }
}
__attribute__((noinline)) static int recurse(int n) {
  int r = 0;
  if (n == 0) run(); else r = recurse(n - 1);
  sink = sink + r;
  return r + 1;
}
int main() { recurse(18); }
