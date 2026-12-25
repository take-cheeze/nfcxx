// What the programs of tests/pathb-jit/host.sh share.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "pathb-jit.h"

inline std::string slurp(const char *path) {
  std::ifstream f(path);
  if (!f) fprintf(stderr, "cannot read %s\n", path), exit(3);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

inline PathbJit *jit_of(const std::string &il, const char *name = "unit", const char *cache = nullptr, int threads = 0) {
  PathbJit *j = pathb_jit_new();
  if (!j || (cache && pathb_jit_cache(j, cache)) || (pathb_jit_threads(j, threads), pathb_jit_add_il(j, name, il.data(), il.size())) || pathb_jit_link(j)) {
    fprintf(stderr, "%s\n", j ? pathb_jit_error(j) : "no context");
    exit(3);
  }
  pathb_jit_init(j);
  return j;
}

template <class F>
F *sym(PathbJit *j, const char *name) {
  void *p = pathb_jit_sym(j, name);
  if (!p) fprintf(stderr, "no $%s\n", name), exit(3);
  return (F *)p;
}

// Prints a line and counts the failures.
struct Checks {
  int failed = 0;
  void operator()(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failed += !ok;
  }
};
