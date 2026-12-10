// nfceval timing (docs/notes/eval.md, "Cost"): the first eval of two small snippets on the route NFCEVAL_JIT selects, cold or warm
// as the cache NFCEVAL_CACHE is, then the cost of each further call. Not a test: tests/eval/run.sh does not run it.
//   nfcxx -I lib/eval -rdynamic tests/eval/bench.cpp lib/eval/nfceval.cpp -o bench && NFCEVAL_CACHE=dir ./bench
#include <time.h>

#include <cstdio>
#include <string>

#include "nfceval.hpp"

static double now_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main() {
  double t0 = now_ms();
  nfceval::Engine eng;
  int x = 20;
  eng.bind("x", x);
  int r = eng.eval<int>("x * 2 + 1");
  double t1 = now_ms();
  std::string s = eng.eval<std::string>(
      "std::string s = \"x=\" + std::to_string(x); try { if (x > 0) throw std::runtime_error(\"!\"); } "
      "catch (const std::exception& e) { s += e.what(); } return s;");
  double t2 = now_ms();
  const int n = 100000;
  for (int i = 0; i < n; ++i) r += eng.eval<int>("x * 2 + 1") & 1;
  double t3 = now_ms();
  std::printf("%s: int snippet %.1f ms, string+exception snippet %.1f ms (driver runs %u, loads %u; machine code: %lu functions "
              "cached, %lu compiled); then %.2f us per eval%s\n",
              eng.route() == nfceval::Engine::Route::qbemir ? "qbemir" : "shared object", t1 - t0, t2 - t1, eng.compiles(),
              eng.loads(), eng.jit_cached(), eng.jit_compiled(), (t3 - t2) * 1e3 / n,
              r == 41 + n && s == "x=20!" ? "" : " WRONG RESULT");
  return 0;
}
