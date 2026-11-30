/* Benchmark driver for lean-pathb: calls leanf_0 (which must loop internally via
 * repeated calls to a hot fun) N times... v1: calls the module's leanf_0 once per
 * iteration from C, timing generic (LEANTIER=0) vs tier takeover.
 * Usage: bench N -- LEANTIER_* env controls the tier. Prints ms total. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "leanrt.h"

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv) {
  long n = argc > 1 ? atol(argv[1]) : 200000;
  LO args, ret;
  long long acc = 0;
  long t0 = now_ms();
  for (long i = 0; i < n; i++) {
    args.tag = LEANRT_SMALL_NAT;
    args.a = i;
    args.b = 0;
    leanf_0(&ret, &args);
    acc += ret.a;
  }
  long t1 = now_ms();
  printf("calls=%ld ms=%ld ns_per_call=%ld acc=%lld\n", n, t1 - t0, n ? (t1 - t0) * 1000000L / n : 0, acc);
  return 0;
}
