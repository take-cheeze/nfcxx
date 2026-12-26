// What tests/pathb-jit/bench.sh measures: a kernel of kernels.ssa, run once inside measured() (which callgrind collects alone).
//   bench KERNELS.ssa KERNEL ARG [slots] [export] [profile [loops] [sites]] [tier N] [time]
// export: every function of the unit is exported. profile: with counts that never run out. tier N: the counts run out after 1000, each hot function
// is compiled again (pathb_jit_tier with size N), and the kernel runs twice before the call that is measured. time: prints the ms of the fastest of
// 15 calls instead of the result.
#include <algorithm>
#include <cstring>
#include <time.h>
#include "host.h"

typedef long Fn(long);
__attribute__((noinline)) long measured(Fn *f, long arg) { return f(arg); }

static PathbJit *j;
static int size = -1;
static long long hot(void *, const char *name, const PathbJitSite *, size_t) {
  if (pathb_jit_tier(j, name, size) < 0 && getenv("BENCH_DEBUG")) fprintf(stderr, "%s\n", pathb_jit_error(j));
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 4) return 2;
  std::string il = slurp(argv[1]);
  bool slots = false, timed = false;
  long long period = 0;
  int what = 0;
  for (int a = 4; a < argc; a++) {
    if (!strcmp(argv[a], "slots")) slots = true;
    else if (!strcmp(argv[a], "profile")) period = 1ll << 60;   // (the counts never run out)
    else if (!strcmp(argv[a], "loops")) what |= PATHB_JIT_LOOPS;
    else if (!strcmp(argv[a], "sites")) what |= PATHB_JIT_SITES;
    else if (!strcmp(argv[a], "time")) timed = true;
    else if (!strcmp(argv[a], "tier") && a + 1 < argc) size = atoi(argv[++a]), period = 1000;
    else if (!strcmp(argv[a], "export"))
      for (size_t at = 0; (at = il.find("\nfunction ", at)) != il.npos; at += 10)
        if (at < 6 || il.compare(at - 6, 6, "export")) il.insert(at, "\nexport");
  }
  j = pathb_jit_new();
  pathb_jit_slots(j, slots);
  pathb_jit_profile(j, period, what, size >= 0 ? hot : nullptr, nullptr);
  if (pathb_jit_add_il(j, "kernels", il.data(), il.size()) || pathb_jit_link(j)) return fprintf(stderr, "%s\n", pathb_jit_error(j)), 3;
  pathb_jit_init(j);
  Fn *f = sym<Fn>(j, argv[2]);
  const long arg = atol(argv[3]);
  long first = 0;
  if (size >= 0) first = f(arg), f(arg);   // (twice: a loop's count runs out at the entry after it)
  const long r = measured(f, arg);
  if (size >= 0) {
    size_t functions, calls, guards;
    pathb_jit_tier_stats(j, &functions, &calls, &guards);
    fprintf(stderr, "bench: %zu functions again, %zu calls inlined, %zu tests%s\n", functions, calls, guards, r == first ? "" : ": ANOTHER RESULT");
  }
  if (timed) {
    double best = 1e9;
    for (int k = 0; k < 15; k++) {
      struct timespec t0, t1;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      measured(f, arg);
      clock_gettime(CLOCK_MONOTONIC, &t1);
      best = std::min(best, (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
    }
    printf("%.2f\n", best);
  } else
    printf("%ld\n", r);
  return 0;
}
