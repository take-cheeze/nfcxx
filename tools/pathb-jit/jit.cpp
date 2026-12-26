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
  Profile profile;
  struct {
    size_t functions = 0, calls = 0, guards = 0;
  } tiers;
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

struct Record {            // of a function that counts (compile.cpp)
  int64_t count;
  Profile *profile;
  uint64_t sites, spare;
  PathbJitSite site[1];
};

// The exported names of a unit become the context's.
void publish(PathbJit *j, Image &im) {
  if (!im.records.empty()) {
    pthread_mutex_lock(&j->profile.lock);
    try {
      for (const auto &r : im.records) j->profile.functions.emplace(r.first, r.second);
    } catch (...) {
      pthread_mutex_unlock(&j->profile.lock);
      throw;
    }
    pthread_mutex_unlock(&j->profile.lock);
  }
  for (const Image::Export &e : im.exports) {
    Name n;
    n.addr = e.addr, n.slot = e.slot, n.tls = e.tls, n.owner = &im;
    if (e.slot) n.body = n.source = &im, n.unit = e.unit, n.code = e.code, im.bodies++;
    j->names.emplace(e.name, n);
  }
}
void forget(PathbJit *j, Image &im) {
  if (!im.records.empty()) {
    pthread_mutex_lock(&j->profile.lock);
    for (const auto &r : im.records) j->profile.functions.erase(r.first);
    pthread_mutex_unlock(&j->profile.lock);
  }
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

// Whether the unit has a function's code as its IL last said it (what pathb_jit_tier compiles, and what the slot gets back).
bool source(PathbJit *j, const Image &im) {
  for (const auto &r : im.replaces)
    if (auto it = j->names.find(r.first); it != j->names.end() && it->second.source == &im) return true;
  return false;
}

// Why a unit that came after the link cannot go, or nothing: no code of another unit has an address of it, and no slot of another unit has its code.
std::string held(PathbJit *j, const Image &im) {
  if (!im.keep.empty()) return "its code imports " + im.keep + ": a handler that it registers cannot run before the exit";
  size_t own = 0;
  for (const Image::Export &e : im.exports) {
    auto it = j->names.find(e.name);
    own += it != j->names.end() && it->second.owner == &im && it->second.body == &im;
  }
  if (source(j, im) && im.bodies <= own) return "it has the code that a function goes back to";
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
// The slot of a function gets the code AT of the image IN.
void code(Name &n, Image *in, uint64_t at) {
  n.body->bodies--, n.body = in, in->bodies++;
  __atomic_store_n(n.slot, at, __ATOMIC_SEQ_CST);
}

// A unit that was loaded after the link becomes the context's: its names, and its code for the earlier units' functions. Its number.
int install(PathbJit *j, std::unique_ptr<Image> im) {
  j->added.reserve(j->added.size() + 1);
  try {
    publish(j, *im);
  } catch (...) {
    forget(j, *im);
    throw;
  }
  Image &i = *im;
  j->added.push_back(std::move(im));
  // Its constructors run before its code for the earlier units' functions can.
  if (j->begun) begin(j, i);
  for (const auto &r : i.replaces) code(j->names.find(r.first)->second, &i, r.second);
  return (int)j->added.size();
}

void drop(PathbJit *j, std::unique_ptr<Image> &im) {
  forget(j, *im);
  __cxa_finalize(im->dso);   // (what its code registered, whether or not it had constructors)
  im.reset();
}
}  // namespace

// A count ran out. It is set high first: the other threads go on, and the function may be this one again.
extern "C" void pathb_jit_hot_(void *record) {
  Record *r = (Record *)record;
  Profile *p = r->profile;
  __atomic_store_n(&r->count, INT64_MAX, __ATOMIC_RELAXED);
  if (!p || !p->hot) return;
  std::string name;
  pthread_mutex_lock(&p->lock);
  try {
    if (auto it = p->functions.find((uint64_t)record); it != p->functions.end()) name = it->second;
  } catch (...) {
  }
  pthread_mutex_unlock(&p->lock);
  const long long next = p->hot(p->user, name.c_str(), r->site, (size_t)r->sites);
  if (next > 0) __atomic_store_n(&r->count, next, __ATOMIC_RELAXED);
}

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
    im->profile = &j->profile;
    load(*im, o, j->units.size(), m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, nullptr, j->cfg.slots);
    publish(j, *im);
    if (j->cfg.profile) im->sources = std::move(j->units);
    j->image = std::move(im);
    j->units.clear();
  });
}

void pathb_jit_profile(PathbJit *j, long long period, int what, PathbJitHot hot, void *user) {
  j->cfg.profile = period > 0 ? period : 0;
  j->cfg.loops = what & PATHB_JIT_LOOPS, j->cfg.sites = what & PATHB_JIT_SITES;
  j->profile.hot = (long long (*)(void *, const char *, const void *, size_t))hot, j->profile.user = user;
}

const char *pathb_jit_name(PathbJit *j, void *address) {
  for (const auto &n : j->names)
    if (!n.second.tls && n.second.addr == (uint64_t)address) return n.first.c_str();
  return nullptr;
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
      im->profile = &j->profile;
      try {
        load(*im, o, 1, m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, &j->names, j->cfg.slots);
        break;
      } catch (const NoSlotCalls &) {   // (rare: a slot of an earlier unit is too far away for the instruction that reads it. Through the stubs, then)
        if (!cfg.slotcalls) throw;
        cfg.slotcalls = false;
      }
    }
    if (cfg.profile) im->sources = units;
    j->functions += functions;
    Image &i = *im;
    id = install(j, std::move(im));
    for (const auto &r : i.replaces) {
      Name &n = j->names.find(r.first)->second;
      n.source = &i, n.unit = 0, n.code = r.second;
      // What has the function's old code inside is not the function's code any more: the slot goes back to the code as the IL said it last.
      for (std::unique_ptr<Image> &t : j->added)
        if (t && t.get() != &i && std::find(t->inlined.begin(), t->inlined.end(), r.first) != t->inlined.end())
          for (const auto &of : t->replaces)
            if (Name &f = j->names.find(of.first)->second; f.body == t.get()) code(f, f.source, f.code);
    }
  });
  return id;
}

int pathb_jit_tier(PathbJit *j, const char *function, int size) {
  int id = -1;
  guarded(j, [&] {
    const auto name = j->image && !j->ended ? j->names.find(function) : j->names.end();
    if (name == j->names.end() || !name->second.slot) throw Failed(std::string("no function ") + function + " with a slot");
    const Name &n = name->second;
    const Image &from = *n.source;
    if (n.unit >= from.sources.size()) throw Failed(std::string("the IL of ") + function + " is not kept (pathb_jit_profile before its unit)");
    Tier t;
    t.function = function;
    t.size = size > 0 ? (size_t)size : 0;
    // what its indirect calls called
    const auto &own = from.locals[n.unit];
    if (const auto r = own.find(ProfPrefix + t.function); r != own.end() && size > 0) {
      const Record *rec = (const Record *)r->second;
      for (size_t k = 0; k < rec->sites; k++) {
        const uint64_t callee = (uint64_t)__atomic_load_n(&rec->site[k].callee, __ATOMIC_RELAXED);
        t.sites.emplace_back();
        if (!callee || rec->site[k].changes != 1) continue;
        for (const auto &l : own)   // a function of the unit: its own, or one that it exports
          if (l.second == callee) t.sites.back() = l.first;
        if (const char *e = pathb_jit_name(j, (void *)callee); e && t.sites.back().empty()) t.sites.back() = e;
      }
    }
    for (const Image::Export &e : from.exports)
      if (const auto it = j->names.find(e.name); e.slot && e.unit == n.unit && it != j->names.end() && it->second.source == &from && it->second.code == e.code)
        t.current.insert(e.name);
    Config cfg = j->cfg;
    cfg.profile = 0;
    Marks m;
    const std::vector<Unit> one{from.sources[n.unit]};   // (the marks are of its text)
    {
      Marks all;
      marks(one, all);
      for (const auto &w : all.weak)
        if (w.first != t.function) m.weak.insert(w);   // (the function's own definition here is not a second one that gives way)
    }
    std::unique_ptr<Image> im;
    for (;;) {
      Tier made = t;
      const std::vector<Object> o{tier(one[0], made, cfg)};
      im = std::make_unique<Image>();
      im->dso = &im->handle;
      im->profile = &j->profile;
      im->origin = &from, im->origin_unit = n.unit;
      try {
        load(*im, o, 1, m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, &j->names, j->cfg.slots);
        im->inlined = std::move(made.inlined);
        j->tiers.calls += made.calls, j->tiers.guards += made.guards;
        break;
      } catch (const NoSlotCalls &) {
        if (!cfg.slotcalls) throw;
        cfg.slotcalls = false;
      }
    }
    if (std::find(im->uses.begin(), im->uses.end(), n.source) == im->uses.end() && n.source != j->image.get()) im->uses.push_back(n.source);
    j->tiers.functions++;
    id = install(j, std::move(im));
  });
  return id;
}

void pathb_jit_tier_stats(PathbJit *j, size_t *functions, size_t *calls, size_t *guards) {
  if (functions) *functions = j->tiers.functions;
  if (calls) *calls = j->tiers.calls;
  if (guards) *guards = j->tiers.guards;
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
  for (bool more = true; more;) {   // (again: one that only a unit that went has used)
    more = false;
    for (std::unique_ptr<Image> &im : j->added)
      if (im && !im->bodies && im->exports.empty() && !source(j, *im) && held(j, *im).empty()) drop(j, im), n++, more = true;
  }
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
