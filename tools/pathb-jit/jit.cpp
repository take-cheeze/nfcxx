// The C interface (pathb-jit.h).
#include "pathb-jit.h"

#include <algorithm>
#include <cstring>
#include <new>

#include "../pathb-cg/alloc.h"
#include "jit.h"

using namespace pjit;

extern "C" {
int __cxa_atexit(void (*)(void *), void *, void *);
void __cxa_finalize(void *);
}

struct PathbJit {
  std::vector<Unit> units;
  std::unique_ptr<Image> image;
  std::string error, dir;
  size_t functions = 0;
  int threads = 0, gdb = -1;
  bool cached = false, begun = false, ended = false;
  char dso = 0;   // its address is the module's identity for __cxa_atexit
};

namespace {
template <class F> int guarded(PathbJit *j, F f) {
  cg::Heap heap;
  try {
    f();
    return 0;
  } catch (const std::bad_alloc &) {
    try {
      j->error = "no memory";
    } catch (...) {
    }
  } catch (const std::exception &e) {
    try {
      j->error = e.what();
    } catch (...) {
    }
  }
  return -1;
}
}  // namespace

extern "C" {

PathbJit *pathb_jit_new(void) { return new (std::nothrow) PathbJit; }

int pathb_jit_add_il(PathbJit *j, const char *name, const char *text, size_t len) {
  return guarded(j, [&] {
    if (j->image) throw Failed("a unit after the link");
    j->units.push_back({name ? name : "?", std::string(text, len)});
  });
}

int pathb_jit_link(PathbJit *j) {
  return guarded(j, [&] {
    if (j->image) throw Failed("linked before");
    Marks m;
    marks(j->units, m);
    std::vector<Object> o;
    std::string key;
    if (!j->dir.empty()) key = cache_key(j->units), j->cached = cache_load(j->dir, key, o, &j->functions);
    if (!j->cached) {
      o = compile(j->units, m, j->threads, &j->functions);
      if (!key.empty()) cache_save(j->dir, key, o, j->functions);
    }
    auto im = std::make_unique<Image>();
    im->dso = &j->dso;
    load(*im, o, j->units.size(), m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0);
    j->image = std::move(im);
    j->units.clear();
  });
}

void *pathb_jit_sym(PathbJit *j, const char *name) {
  if (!j->image) return nullptr;
  Image &im = *j->image;
  const std::string n = name;
  auto t = im.tlsvars.find(n);
  if (t != im.tlsvars.end()) {
    TlsVar v{&im.tls, t->second};
    return tls_get(&v);
  }
  auto g = im.globals.find(n);
  if (g != im.globals.end()) return (void *)g->second;
  for (auto &u : im.locals) {
    auto l = u.find(n);
    if (l != u.end()) return (void *)l->second;
  }
  return nullptr;
}

void pathb_jit_init(PathbJit *j) {
  if (!j->image || j->begun) return;
  j->begun = true;
  // as .init_array and .fini_array: by priority, the destructors the other way round, and after what the constructors register
  std::vector<Image::Entry> &s = j->image->startup;
  std::stable_sort(s.begin(), s.end(), [](const Image::Entry &a, const Image::Entry &b) { return a.prio < b.prio; });
  for (const Image::Entry &e : s)
    if (e.fini) __cxa_atexit((void (*)(void *))e.fn, nullptr, &j->dso);
  for (const Image::Entry &e : s)
    if (!e.fini) ((void (*)())e.fn)();
}

int pathb_jit_fini(PathbJit *j) {
  if (!j->begun || j->ended) return 0;
  if (!j->image->keep.empty()) return guarded(j, [&] { throw Failed("the code imports " + j->image->keep + ": a handler that it registers cannot run before the exit"); });
  j->ended = true;
  __cxa_finalize(&j->dso);
  return 0;
}

int pathb_jit_cache(PathbJit *j, const char *dir) {
  return guarded(j, [&] {
    if (!j->units.empty() || j->image) throw Failed("a cache after a unit");
    j->dir = dir;
  });
}

int pathb_jit_cache_trim(const char *dir, unsigned long long max) {
  try {
    return cache_trim(dir, max, nullptr);
  } catch (const std::exception &) {
    return -1;
  }
}

size_t pathb_jit_functions(PathbJit *j, int *cached) {
  if (cached) *cached = j->cached;
  return j->functions;
}

void pathb_jit_threads(PathbJit *j, int n) { j->threads = n; }
void pathb_jit_gdb(PathbJit *j, int on) { j->gdb = on != 0; }
const char *pathb_jit_error(PathbJit *j) { return j->error.c_str(); }

void pathb_jit_free(PathbJit *j) {
  if (!j || pathb_jit_fini(j)) return;
  cg::Heap heap;
  delete j;
}

}  // extern "C"
