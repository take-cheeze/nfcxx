// pathb-jit: runs IL files in this process (docs/notes/pathb-jit.md).
//
//   pathb-jit [--time] [--slots] [--profile N] [--tier SIZE] [--osr SIZE] [--auto | --auto-thread] [--cache DIR] [--threads N] [-l LIB]... FILE.ssa... [-- ARG...]
//   pathb-jit --cache-trim DIR
//
// The exit status is that of their main; 2: usage or a file; 3: IL that does not compile or link.
#include <dlfcn.h>
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pathb-jit.h"

namespace {

#if defined __APPLE__
constexpr char Library[] = ".dylib";
#else
constexpr char Library[] = ".so";
#endif

double now() {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

// --profile: counts the calls, and asks for the next one after as many entries again
// --tier: a function whose count ran out is compiled again with what it calls inlined, and counts no more
// --osr: a frame whose count runs out in a loop goes over to new code there (pathb_jit_osr)
// --auto: all of that by itself, with the library's sizes and period (pathb_jit_auto; --profile N: another period); --auto-thread: in a thread of its own
long long hots;
PathbJit *jit;
int tiersize = -1;
long long hot(void *period, const char *name, const PathbJitSite *, size_t) {
  __atomic_fetch_add(&hots, 1, __ATOMIC_RELAXED);
  if (tiersize >= 0) {
    if (pathb_jit_tier(jit, name, tiersize) < 0 && getenv("PATHB_JIT_TIER_ERRORS")) fprintf(stderr, "pathb-jit: %s\n", pathb_jit_error(jit));
    return 0;
  }
  return *(long long *)period;
}

int usage() {
  fputs("usage: pathb-jit [--time] [--slots] [--profile N] [--tier SIZE] [--osr SIZE] [--auto | --auto-thread] [--cache DIR] [--threads N] [-l LIB]... FILE.ssa... [-- ARG...]\n"
        "       pathb-jit --cache-trim DIR\n", stderr);
  return 2;
}

bool slurp(const char *path, std::string &s) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  char b[1 << 16];
  for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
  bool ok = !ferror(f);
  fclose(f);
  return ok;
}

}  // namespace

int main(int argc, char **argv) {
  std::vector<const char *> files;
  const char *cache = nullptr;
  int threads = 0, a = 1, osrsize = -1, automatic = 0;
  bool timing = false, slots = false;
  long long period = 0;
  if (argc == 3 && !strcmp(argv[1], "--cache-trim")) {
    if (!pathb_jit_cache_trim(argv[2], 0)) return 0;
    fprintf(stderr, "pathb-jit: cannot read the cache %s\n", argv[2]);
    return 2;
  }
  for (; a < argc; a++) {
    const std::string s = argv[a];
    if (s == "--") break;
    if (s == "--time") timing = true;
    else if (s == "--slots") slots = true;
    else if (s == "--auto") automatic = 1;
    else if (s == "--auto-thread") automatic = 2;
    else if (s == "--profile" && a + 1 < argc) period = atoll(argv[++a]);
    else if (s == "--tier" && a + 1 < argc) tiersize = atoi(argv[++a]);
    else if (s == "--osr" && a + 1 < argc) osrsize = atoi(argv[++a]);
    else if (s == "--cache" && a + 1 < argc) cache = argv[++a];
    else if (s == "--threads" && a + 1 < argc) threads = atoi(argv[++a]);
    else if (s.compare(0, 2, "-l") == 0 && (s.size() > 2 || a + 1 < argc)) {   // a library whose symbols the code may use: a name or a file
      std::string l = s.size() > 2 ? s.substr(2) : argv[++a];
      if (l.find('/') == l.npos && l.find('.') == l.npos) l = "lib" + l + Library;
      if (!dlopen(l.c_str(), RTLD_NOW | RTLD_GLOBAL)) return fprintf(stderr, "pathb-jit: %s\n", dlerror()), 2;
    } else if (s[0] == '-') return usage();
    else files.push_back(argv[a]);
  }
  if (files.empty()) return usage();
  PathbJit *j = pathb_jit_new();
  if (cache && pathb_jit_cache(j, cache)) return fprintf(stderr, "pathb-jit: %s\n", pathb_jit_error(j)), 2;
  pathb_jit_threads(j, threads);
  if (!automatic) pathb_jit_slots(j, slots);
  if (automatic && pathb_jit_auto(j, automatic - 1)) return fprintf(stderr, "pathb-jit: %s\n", pathb_jit_error(j)), 3;
  jit = j;
  if (period > 0) pathb_jit_profile(j, period, PATHB_JIT_LOOPS | PATHB_JIT_SITES, hot, &period);
  if (period > 0 && osrsize >= 0 && !automatic) pathb_jit_osr(j, osrsize);
  std::vector<std::string> text(files.size());
  for (size_t k = 0; k < files.size(); k++)
    if (!slurp(files[k], text[k])) return fprintf(stderr, "pathb-jit: cannot read %s\n", files[k]), 2;
  const double t0 = now();
  for (size_t k = 0; k < files.size(); k++)
    if (pathb_jit_add_il(j, files[k], text[k].data(), text[k].size())) return fprintf(stderr, "pathb-jit: %s\n", pathb_jit_error(j)), 3;
  if (pathb_jit_link(j)) return fprintf(stderr, "pathb-jit: %s\n", pathb_jit_error(j)), 3;
  const double t1 = now();
  pathb_jit_init(j);
  auto entry = (int (*)(int, char **))pathb_jit_sym(j, "main");
  if (!entry) return fprintf(stderr, "pathb-jit: no main\n"), 3;
  char **args = argv + (a < argc ? a : argc - 1);   // (in the place of what is before them)
  args[0] = (char *)files[0];
  const int rc = entry((int)(argv + argc - args), args);
  if (timing) {
    int cached;
    const size_t n = pathb_jit_functions(j, &cached);
    fflush(stdout);
    fprintf(stderr, "pathb-jit: %zu functions %s in %.2f ms, run in %.2f ms\n", n, cached ? "from the cache" : "compiled", t1 - t0, now() - t1);
    if (period > 0 && !automatic) fprintf(stderr, "pathb-jit: %lld counts ran out\n", hots);
    if (osrsize >= 0 || automatic) {
      size_t made, refused, entered;
      pathb_jit_osr_stats(j, &made, &refused, &entered);
      fprintf(stderr, "pathb-jit: %zu continuations, %zu refused, %zu frames left their code\n", made, refused, entered);
    }
    if (tiersize >= 0 || automatic) {
      size_t fns, calls, guards;
      pathb_jit_tier_stats(j, &fns, &calls, &guards);
      if (cache) fprintf(stderr, "pathb-jit: %zu of them and of the continuations from the cache\n", pathb_jit_tier_cached(j));
      fprintf(stderr, "pathb-jit: %zu functions again, %zu calls inlined, %zu tests of a callee\n", fns, calls, guards);
    }
  }
  exit(rc);   // (the code stays: the program's own exit handlers are in it)
}
