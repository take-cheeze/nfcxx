// What the jit route's adaptive mode gains (docs/notes/eval.md, "Adaptive"): snippets that call through pointers, small functions or nothing,
// each evaluated WARM times and then EVALS times inside measured(), which callgrind can collect alone
// (valgrind --tool=callgrind --toggle-collect='*measured*'). Not a test: tests/eval/run.sh does not run it.
//   nfcxx -I lib/eval -rdynamic tests/eval/bench_adapt.cpp lib/eval/nfceval.cpp -o bench && NFCEVAL_CACHE=dir ./bench [N [EVALS [WARM [NAME]]]]
//   NFCEVAL_JIT_ADAPT=1 ./bench ...     the same, adaptive
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "nfceval.hpp"

static double now_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

struct Snippet {
  const char* name;
  const char* prelude;
  const char* code;
};

static const Snippet snippets[] = {
    // small functions of the prelude, called in a loop: Path B has inlined them before the JIT sees the IL
    {"helpers", "static inline long sq(long x) { return x * x + 1; }\nstatic long mix(long a, long b) { return (a ^ b) + sq(a); }\n",
     "long s = 0; for (long i = 0; i < n; ++i) s += mix(i, s); return s;"},
    // a loop without calls
    {"kernel", "", "long s = 0; for (long i = 0; i < n; ++i) { long x = i % 97; while (x > 1) { x = x & 1 ? 3 * x + 1 : x / 2; ++s; } } return s;"},
    // a function pointer from a table
    {"fnptr", "static long add1(long x) { return x + 1; }\nstatic long dbl(long x) { return 2 * x; }\nstatic long (*const tab[2])(long) = {add1, dbl};\n",
     "long (*f)(long) = tab[n & 1]; long s = 0; for (long i = 0; i < n; ++i) s += f(i); return s;"},
    // a virtual function
    {"virtual",
     "struct Shape { virtual long area(long) const = 0; virtual ~Shape() {} };\n"
     "struct Sq : Shape { long area(long x) const override { return x * x; } };\n"
     "struct Tri : Shape { long area(long x) const override { return x * x / 2; } };\n"
     "static const Shape* pick(long k) { static Sq s; static Tri t; return k & 1 ? (const Shape*)&t : &s; }\n",
     "const Shape* p = pick(n); long s = 0; for (long i = 0; i < n; ++i) s += p->area(i); return s;"},
    // std::function
    {"function", "#include <functional>\n",
     "std::function<long(long)> f = [](long x) { return x * 3 + 1; }; long s = 0; for (long i = 0; i < n; ++i) s += f(i); return s;"},
    // std::vector
    {"vector", "#include <vector>\n",
     "std::vector<long> v(n), w(n); for (long i = 0; i < n; ++i) { v[i] = i; w[i] = i + 1; } long s = 0; "
     "for (std::size_t i = 0; i < v.size(); ++i) s += v[i] * w[i]; return s;"},
};

__attribute__((noinline)) static long measured(nfceval::Engine& eng, const char* code, int evals) {
  long r = 0;
  for (int i = 0; i < evals; ++i) r += eng.eval<long>(code);
  return r;
}

int main(int argc, char** argv) {
  long n = argc > 1 ? std::atol(argv[1]) : 1000;
  int evals = argc > 2 ? std::atoi(argv[2]) : 1000, warm = argc > 3 ? std::atoi(argv[3]) : 50;
  for (const Snippet& s : snippets) {
    if (argc > 4 && std::string(argv[4]) != s.name) continue;
    nfceval::Engine eng;
    eng.set_route(nfceval::Engine::Route::jit);
    eng.bind("n", n);
    eng.prelude(s.prelude);
    long first = 0;
    for (int i = 0; i < warm; ++i) first = eng.eval<long>(s.code);
    double t0 = now_ms();
    long r = measured(eng, s.code, evals);
    double t1 = now_ms();
    std::printf("%-9s %9.2f us per eval, %lu functions compiled again%s\n", s.name, (t1 - t0) * 1e3 / evals, eng.jit_tiered(),
                r == first * evals ? "" : " WRONG RESULT");
  }
  return 0;
}
