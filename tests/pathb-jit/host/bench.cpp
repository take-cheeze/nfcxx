// What tests/pathb-jit/bench.sh measures: a kernel of kernels.ssa, run once inside measured() (which callgrind collects alone).
//   bench KERNELS.ssa KERNEL ARG [slots] [export] [profile [loops] [sites]]     export: every function of the unit is exported
#include <cstring>
#include "host.h"

typedef long Fn(long);
__attribute__((noinline)) long measured(Fn *f, long arg) { return f(arg); }

int main(int argc, char **argv) {
  if (argc < 4) return 2;
  std::string il = slurp(argv[1]);
  bool slots = false;
  long long period = 0;
  int what = 0;
  for (int a = 4; a < argc; a++) {
    if (!strcmp(argv[a], "slots")) slots = true;
    else if (!strcmp(argv[a], "profile")) period = 1ll << 60;   // (the counts never run out)
    else if (!strcmp(argv[a], "loops")) what |= PATHB_JIT_LOOPS;
    else if (!strcmp(argv[a], "sites")) what |= PATHB_JIT_SITES;
    else if (!strcmp(argv[a], "export"))
      for (size_t at = 0; (at = il.find("\nfunction ", at)) != il.npos; at += 10)
        if (at < 6 || il.compare(at - 6, 6, "export")) il.insert(at, "\nexport");
  }
  PathbJit *j = pathb_jit_new();
  pathb_jit_slots(j, slots);
  pathb_jit_profile(j, period, what, nullptr, nullptr);
  if (pathb_jit_add_il(j, "kernels", il.data(), il.size()) || pathb_jit_link(j)) return fprintf(stderr, "%s\n", pathb_jit_error(j)), 3;
  pathb_jit_init(j);
  Fn *f = sym<Fn>(j, argv[2]);
  printf("%ld\n", measured(f, atol(argv[3])));
  return 0;
}
