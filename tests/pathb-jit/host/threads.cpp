// Contexts made, linked, run and freed in several threads at once, each unit compiled by one thread and by several: the results are the same, and
// memory does not grow.
//   threads KERNELS.ssa
#include <atomic>
#include <sys/mman.h>
#include <thread>
#include <vector>
#include "host.h"

static const struct {
  const char *name;
  long arg;
} ks[] = {{"kfib", 18}, {"kcollatz", 2}, {"kdot", 4}, {"kmatmul", 1}};

static long resident() {
  long all = 0, r = 0;
  std::ifstream("/proc/self/statm") >> all >> r;
  return r * 4;   // KB
}

int main(int, char **argv) {
  std::string il = slurp(argv[1]), big = il;
  // The same again under other names, so that there is enough for several threads.
  for (int k = 0; k < 12; k++) {
    big += "\n";
    for (size_t i = 0; i < il.size(); i++) {
      big += il[i];
      if (il[i] == '$' && (il[i + 1] == 'k' || il.compare(i, 4, "$fib") == 0)) big += "u" + std::to_string(k);
    }
  }
  Checks check;
  PathbJit *ref = jit_of(il, "kernels", nullptr, 1);
  long want[4];
  for (int i = 0; i < 4; i++) want[i] = sym<long(long)>(ref, ks[i].name)(ks[i].arg);
  std::atomic<int> wrong{0};
  auto rounds = [&](int n) {
    std::vector<std::thread> th;
    for (int t = 0; t < 4; t++)
      th.emplace_back([&, t] {
        for (int r = 0; r < n; r++) {
          PathbJit *j = jit_of(r & 1 ? big : il, "kernels", nullptr, 1 + (r + t) % 4);
          for (int i = 0; i < 4; i++) wrong += sym<long(long)>(j, ks[i].name)(ks[i].arg) != want[i];
          if (r & 1) wrong += sym<long(long)>(j, "u7kfib")(18) != want[0];
          pathb_jit_free(j);
        }
      });
    for (auto &x : th) x.join();
  };
  rounds(6);
  const long before = resident();
  rounds(30);
  const long grew = resident() - before;
  check(!wrong, "the kernels, compiled in four threads at once");
  check(grew < 20000, ("the contexts are freed: " + std::to_string(grew) + " KB more").c_str());
  return check.failed != 0;
}
