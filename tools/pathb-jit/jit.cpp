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
  std::unique_ptr<Image> image;                 // of the link
  std::vector<std::unique_ptr<Image>> added;    // of the units after it, by their number less one; null: removed
  Names names;                                  // what they export
  Config cfg;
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
// The units' objects: from the cache, or compiled and kept there.
std::vector<Object> objects(PathbJit *j, const std::vector<Unit> &units, const Marks &m, size_t *functions, bool *cached, const Config &cfg) {
  std::vector<Object> o;
  std::string key;
  *cached = false;
  if (!j->dir.empty()) key = cache_key(units, cfg.key()), *cached = cache_load(j->dir, key, o, functions);
  if (!*cached) {
    o = compile(units, m, j->threads, functions, cfg);
    if (!key.empty()) cache_save(j->dir, key, o, *functions);
  }
  return o;
}

// The exported names of a unit become the context's.
void publish(PathbJit *j, Image &im) {
  for (const Image::Export &e : im.exports) {
    Name n;
    n.addr = e.addr, n.slot = e.slot, n.tls = e.tls, n.owner = &im;
    if (e.slot) n.body = &im, im.bodies++;
    j->names.emplace(e.name, n);
  }
}
void forget(PathbJit *j, Image &im) {
  for (const Image::Export &e : im.exports) {
    auto it = j->names.find(e.name);
    if (it == j->names.end() || it->second.owner != &im) continue;
    if (it->second.body) it->second.body->bodies--;
    j->names.erase(it);
  }
}

void begin(PathbJit *j, Image &im) {
  if (im.begun) return;
  im.begun = true;
  // as .init_array and .fini_array: by priority, the destructors the other way round, and after what the constructors register
  std::vector<Image::Entry> &s = im.startup;
  std::stable_sort(s.begin(), s.end(), [](const Image::Entry &a, const Image::Entry &b) { return a.prio < b.prio; });
  for (const Image::Entry &e : s)
    if (e.fini) __cxa_atexit((void (*)(void *))e.fn, nullptr, im.dso);
  for (const Image::Entry &e : s)
    if (!e.fini) ((void (*)())e.fn)();
}

// Why a unit that came after the link cannot go, or nothing: no code of another unit has an address of it, and no slot of another unit has its code.
std::string held(PathbJit *j, const Image &im) {
  if (!im.keep.empty()) return "its code imports " + im.keep + ": a handler that it registers cannot run before the exit";
  size_t own = 0;
  for (const Image::Export &e : im.exports) {
    auto it = j->names.find(e.name);
    own += it != j->names.end() && it->second.owner == &im && it->second.body == &im;
  }
  if (im.bodies > own) {
    for (const auto &r : im.replaces)
      if (auto it = j->names.find(r.first); it != j->names.end() && it->second.body == &im) return "it has the current code of " + r.first;
    return "it has the current code of a function";
  }
  for (size_t k = 0; k < j->added.size(); k++)
    if (const Image *o = j->added[k].get(); o && o != &im && std::find(o->uses.begin(), o->uses.end(), &im) != o->uses.end())
      return "unit " + std::to_string(k + 1) + " uses what it defines";
  return {};
}
void drop(PathbJit *j, std::unique_ptr<Image> &im) {
  forget(j, *im);
  __cxa_finalize(im->dso);   // (what its code registered, whether or not it had constructors)
  im.reset();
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
    const std::vector<Object> o = objects(j, j->units, m, &j->functions, &j->cached, j->cfg);
    auto im = std::make_unique<Image>();
    im->dso = &j->dso;
    load(*im, o, j->units.size(), m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, nullptr, j->cfg.slots);
    publish(j, *im);
    j->image = std::move(im);
    j->units.clear();
  });
}

void pathb_jit_slots(PathbJit *j, int on) {
  if (!j->image && j->units.empty()) j->cfg.slots = j->cfg.slotcalls = on != 0;
}

int pathb_jit_update(PathbJit *j, const char *name, const char *text, size_t len) {
  int id = -1;
  guarded(j, [&] {
    if (!j->image) throw Failed("a unit of pathb_jit_update before the link");
    if (j->ended) throw Failed("a unit after pathb_jit_fini");
    const std::vector<Unit> units{{name ? name : "?", std::string(text, len)}};
    Marks m;
    marks(units, m);
    size_t functions = 0;
    bool cached = false;
    Config cfg = j->cfg;
    std::unique_ptr<Image> im;
    for (;;) {
      const std::vector<Object> o = objects(j, units, m, &functions, &cached, cfg);
      im = std::make_unique<Image>();
      im->dso = &im->handle;
      try {
        load(*im, o, 1, m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, &j->names, j->cfg.slots);
        break;
      } catch (const NoSlotCalls &) {   // (rare: a slot of an earlier unit is too far away for the instruction that reads it. Through the stubs, then)
        if (!cfg.slotcalls) throw;
        cfg.slotcalls = false;
      }
    }
    j->added.reserve(j->added.size() + 1);
    try {
      publish(j, *im);
    } catch (...) {
      forget(j, *im);
      throw;
    }
    j->functions += functions;
    Image &i = *im;
    j->added.push_back(std::move(im));
    id = (int)j->added.size();
    // Its constructors run before its code for the earlier units' functions can.
    if (j->begun) begin(j, i);
    for (const auto &r : i.replaces) {
      Name &n = j->names.find(r.first)->second;
      n.body->bodies--, n.body = &i, i.bodies++;
      __atomic_store_n(n.slot, r.second, __ATOMIC_SEQ_CST);
    }
  });
  return id;
}

int pathb_jit_remove(PathbJit *j, int unit) {
  return guarded(j, [&] {
    if (unit < 1 || (size_t)unit > j->added.size() || !j->added[(size_t)unit - 1]) throw Failed("no unit " + std::to_string(unit));
    std::unique_ptr<Image> &im = j->added[(size_t)unit - 1];
    if (std::string why = held(j, *im); !why.empty()) throw Failed("unit " + std::to_string(unit) + " stays: " + why);
    drop(j, im);
  });
}

int pathb_jit_collect(PathbJit *j) {
  int n = 0;
  cg::Heap heap;
  for (std::unique_ptr<Image> &im : j->added)
    if (im && !im->bodies && im->exports.empty() && held(j, *im).empty()) drop(j, im), n++;
  while (!j->added.empty() && !j->added.back()) j->added.pop_back();   // (the numbers of the last ones are given again)
  return n;
}

size_t pathb_jit_units(PathbJit *j, size_t *bytes) {
  size_t n = 0, b = j->image ? j->image->len : 0;
  for (const std::unique_ptr<Image> &im : j->added)
    if (im) n++, b += im->len;
  if (bytes) *bytes = b;
  return n;
}

void *pathb_jit_sym(PathbJit *j, const char *name) {
  if (!j->image) return nullptr;
  const std::string n = name;
  if (auto g = j->names.find(n); g != j->names.end()) {
    if (!g->second.tls) return (void *)g->second.addr;
    TlsVar v{&g->second.owner->tls, (size_t)g->second.addr};
    return tls_get(&v);
  }
  // a unit's own: of the link's units first, then of the later ones
  for (size_t k = 0; k <= j->added.size(); k++) {
    Image *im = k ? j->added[k - 1].get() : j->image.get();
    if (!im) continue;
    for (auto &u : im->locals)
      if (auto l = u.find(n); l != u.end()) return (void *)l->second;
    if (auto t = im->tlsvars.find(n); t != im->tlsvars.end()) {
      TlsVar v{&im->tls, t->second};
      return tls_get(&v);
    }
  }
  return nullptr;
}

void pathb_jit_init(PathbJit *j) {
  if (!j->image || j->begun) return;
  j->begun = true;
  begin(j, *j->image);
  for (std::unique_ptr<Image> &im : j->added)
    if (im) begin(j, *im);
}

int pathb_jit_fini(PathbJit *j) {
  if (!j->begun || j->ended) return 0;
  const std::string *keep = &j->image->keep;
  for (const std::unique_ptr<Image> &im : j->added)
    if (im && keep->empty()) keep = &im->keep;
  if (!keep->empty()) return guarded(j, [&] { throw Failed("the code imports " + *keep + ": a handler that it registers cannot run before the exit"); });
  j->ended = true;
  for (size_t k = j->added.size(); k-- > 0;)
    if (j->added[k]) __cxa_finalize(j->added[k]->dso);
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
