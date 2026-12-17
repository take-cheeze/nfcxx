/* Timing driver of the contrastive probes (tools/probes/probe.rb, docs/notes/probes.md).
   probe.rb generates probes.s (functions pa_<name> / pb_<name>, the A and B variant of each probe) and table.h
   (the table P below); this file times each pair and checks that both variants produce the same live-out state.
   Output, one line per probe: <name> <A tsc/iter> <B tsc/iter> <ok|MISMATCH>
   The unit is TSC ticks per loop iteration, not core cycles: only the ratio A/B is meaningful.
   usage: probe_main <iters> <reps> [name...] */
#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <x86intrin.h>

typedef void (*probe_fn)(long iters, const void *buf, void *out);
struct probe { const char *name; probe_fn a, b; int nlive; };
#include "table.h"

static uint8_t buf[8192] __attribute__((aligned(64)));
/* up to 8 live-out slots of 16 bytes */
static uint8_t out_a[256] __attribute__((aligned(64))), out_b[256] __attribute__((aligned(64)));

static double time_one(probe_fn f, long iters, void *out) {
  memset(out, 0, 256);
  _mm_lfence();
  uint64_t t0 = __rdtsc();
  f(iters, buf, out);
  _mm_lfence();
  uint64_t t1 = __rdtscp(&(unsigned){0});
  return (double)(t1 - t0) / (double)iters;
}

int main(int argc, char **argv) {
  long iters = argc > 1 ? atol(argv[1]) : 4000000;
  int reps = argc > 2 ? atoi(argv[2]) : 9;
  /* pin to the current CPU so that the TSC and the caches stay put */
  int cpu = sched_getcpu();
  if (cpu >= 0) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpu, &s); sched_setaffinity(0, sizeof s, &s); }
  uint64_t x = 0x9E3779B97F4A7C15ull;
  for (size_t i = 0; i < sizeof buf; i += 8) {
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    uint64_t v = x | 0x0001000100010001ull; /* odd lanes: pmuludq / paddd stay away from zero */
    memcpy(buf + i, &v, 8);
  }
  int bad = 0;
  for (size_t k = 0; k < sizeof P / sizeof P[0]; k++) {
    if (argc > 3) {
      int want = 0;
      for (int i = 3; i < argc; i++) if (!strcmp(argv[i], P[k].name)) want = 1;
      if (!want) continue;
    }
    double ba = 1e30, bb = 1e30;
    time_one(P[k].a, iters / 8 + 1, out_a); /* warm up */
    time_one(P[k].b, iters / 8 + 1, out_b);
    for (int r = 0; r < reps; r++) { /* A B A B ...: slow drift hits both alike; keep the minimum */
      double ta = time_one(P[k].a, iters, out_a), tb = time_one(P[k].b, iters, out_b);
      if (ta < ba) ba = ta;
      if (tb < bb) bb = tb;
    }
    int same = memcmp(out_a, out_b, (size_t)P[k].nlive * 16) == 0;
    if (!same) bad = 1;
    printf("%s %.3f %.3f %s\n", P[k].name, ba, bb, same ? "ok" : "MISMATCH");
  }
  return bad;
}
