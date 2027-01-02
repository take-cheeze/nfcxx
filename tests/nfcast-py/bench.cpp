// nfcast-py microbenchmarks (tests/nfcast-py/bench.sh): timings for the hot paths the quickening and
// inline caches specialize, so a change to a cache or handler is measured, not asserted. Not part of
// run.sh: wall-clock numbers are for comparing builds on one machine, not for pass/fail.
#include <chrono>
#include <cstdio>
#include <string>

#include "nfcast_py.hpp"

using namespace nfcast::py;

static void run(const char* name, const std::string& src, std::uint64_t ops) {
  State S;
  S.tier_warm = 1;  // measure the specialized tier, not the feedback-only warmup tier
  auto t0 = std::chrono::steady_clock::now();
  Result r = S.exec(src, "<bench>");
  auto t1 = std::chrono::steady_clock::now();
  double secs = std::chrono::duration<double>(t1 - t0).count();
  std::printf("%-18s %10llu ops  %7.3f s  %10.0f ops/s  quickened=%llu deopts=%llu  %s\n", name,
              static_cast<unsigned long long>(ops), secs, secs > 0 ? static_cast<double>(ops) / secs : 0.0,
              static_cast<unsigned long long>(S.stats.quickened), static_cast<unsigned long long>(S.stats.deopts),
              r.ok() ? "" : (r.exc_type + ": " + r.message).c_str());
}

int main() {
  run("int-loop", "def run():\n    s = 0\n    for i in range(2000000):\n        s = s + i\nrun()\n", 2000000);
  run("float-loop", "def run():\n    s = 0.0\n    for i in range(2000000):\n        s = s + i * 0.5\nrun()\n", 2000000);
  run("global-load", "x = 1\ndef run():\n    s = 0\n    for i in range(2000000):\n        s += x\n    return s\nrun()\n", 2000000);
  run("list-subscr", "def run():\n    xs = list(range(1000))\n    s = 0\n    for i in range(2000000):\n        s += xs[i % 1000]\nrun()\n", 2000000);
  run("dict-subscr", "def run():\n    d = {str(i): i for i in range(1000)}\n    s = 0\n    for i in range(1000000):\n        s += d[str(i % 1000)]\nrun()\n", 1000000);
  run("method-call", "class C:\n    def get(self, i):\n        return i + 1\ndef run():\n    c = C()\n    s = 0\n    for i in range(200000):\n        s += c.get(i)\nrun()\n", 200000);
  run("kw-call", "def add3(a, b, c):\n    return a + b + c\ndef run():\n    s = 0\n    for i in range(200000):\n        s += add3(a=i, b=1, c=2)\nrun()\n", 200000);
  run("kwargs-call", "def add3(a, b, c):\n    return a + b + c\ndef run():\n    s = 0\n    for i in range(200000):\n        s += add3(1, **{\"b\": 2, \"c\": 3})\nrun()\n", 200000);
  run("str-method", "def run():\n    s = \"hello world\"\n    t = 0\n    for i in range(200000):\n        t += len(s.upper())\nrun()\n", 200000);
  run("nested-call", "def f(x):\n    return x * 2\ndef run():\n    s = 0\n    for i in range(500000):\n        s += f(i)\nrun()\n", 500000);
  run("tuple-iter", "def run():\n    t = tuple(range(100))\n    s = 0\n    for _ in range(20000):\n        for x in t:\n            s += x\nrun()\n", 2000000);
  return 0;
}
