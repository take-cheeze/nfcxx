// Exceptions through the code: thrown by native code below its frames and caught by native code above them, or by its own landing pads; memory of
// dynamic allocs; thrown by the code itself (throw.cpp); in one thread and in several, with code that comes from the cache too.
//   eh EH.ssa EH-REC.ssa EH-PADS.ssa CACHE-DIR [THROW.ssa]
#include <atomic>
#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif
#include <stdexcept>
#include <thread>
#include <vector>
#include "host.h"

// the bytes that are allocated now
static size_t heap() {
#ifdef __APPLE__
  malloc_statistics_t s;
  malloc_zone_statistics(nullptr, &s);
  return s.size_in_use;
#else
  return mallinfo2().uordblks;
#endif
}

extern "C" long thrower(long c) {
  if (c > 100) throw (int)c;
  return c * 2;
}

int main(int argc, char **argv) {
  if (argc < 5) return 2;
  Checks check;
  const std::string il = slurp(argv[1]);
  for (int run = 0; run < 2; run++) {
    PathbJit *j = jit_of(il, "eh.ssa", argv[4]);
    int cached = 0;
    pathb_jit_functions(j, &cached);
    check(cached == run, run ? "from the cache" : "compiled");
    auto outer = sym<long(long, long, double, int)>(j, "outer");
    check(outer(1, 2, 0.5, 3) == 8, "no exception");
    int caught = 0;
    for (int n = 0; n < 1000; n++) try {
        outer(100, n + 1, 0.5, 3);
      } catch (int e) {
        caught += e == 101 + n;
      }
    check(caught == 1000, "an exception through two frames");
    auto dynloop = sym<long(long, long)>(j, "dynloop");   // 10 blocks of 4 KB a call
    long wrong = 0;
    caught = 0;
    const size_t used = heap();
    for (int n = 0; n < 1000; n++) {
      wrong += dynloop(10, 1) != 93;
      try {
        dynloop(10, 100 + n);
      } catch (int e) {
        caught += e == 145 + n;
      }
    }
    check(!wrong && caught == 1000 && (long)(heap() - used) < 100000, "dynamic allocs");
    if (run) pathb_jit_free(j);   // (the other one's code stays: two contexts of the same units)
  }

  PathbJit *r = jit_of(slurp(argv[2])), *p = jit_of(slurp(argv[3]));
  auto rec = sym<long(long, long)>(r, "rec");
  auto catchrec = sym<long(long, long, long)>(p, "catchrec");
  std::atomic<int> wrong{0};
  std::vector<std::thread> th;
  for (int t = 0; t < 4; t++)
    th.emplace_back([&, t] {
      for (int n = 0; n < 250; n++) {
        try {
          rec(30 + t, 71 + n % 20);
          wrong++;
        } catch (int x) {
          wrong += x != 71 + n % 20 + 30 + t;
        }
        wrong += rec(30, n % 40) != 2 * (n % 40 + 30) + 30;
        long d = 8 + t, k = 1 + (n + t) % d;
        wrong += catchrec(d, 95, k) != 95 + d + 1000 * k + (d - k);
      }
    });
  for (auto &x : th) x.join();
  check(!wrong, "exceptions in four threads, caught by the host and by landing pads");

  if (argc > 5) {
    PathbJit *j = jit_of(slurp(argv[5]));
    auto entry = sym<long(int, int *)>(j, "jit_entry");
    int g = 0, caught = 0;
    for (int i = 0; i < 5; i++) try {
        entry(4 + i, &g);
      } catch (const std::out_of_range &x) {
        caught += std::string(x.what()) == "deep";
      }
    check(caught == 5 && g == 50, "thrown by C++ code of Path B, caught by the host");
  }
  return check.failed != 0;
}
