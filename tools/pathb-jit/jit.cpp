// The C interface (pathb-jit.h).
#include "pathb-jit.h"

#include <algorithm>
#include <cstring>
#include <csignal>
#include <deque>
#include <map>
#include <new>

#include <unistd.h>

#include "../pathb-cg/alloc.h"
#include "jit.h"

using namespace pjit;

extern "C" {
int __cxa_atexit(void (*)(void *), void *, void *);
void __cxa_finalize(void *);
}

// pathb_jit_auto with a thread: what it is to compile. The thread starts with the first job.
struct Helper {
  struct Job {
    void *record;
    long long block;       // -1: the function
  };
  std::deque<Job> jobs;
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t more = PTHREAD_COND_INITIALIZER;
  pthread_t thread{};
  pid_t process = 0;       // that it was started in (a child of fork has no such thread)
  bool wanted = false, started = false, stop = false;
  Helper *next = nullptr;  // in the list of those that run
};

struct PathbJit {
  Helper helper;
  std::vector<Unit> units;
  std::unique_ptr<Image> image;                 // of the link
  std::vector<std::unique_ptr<Image>> added;    // of the units after it, by their number less one; null: removed
  Names names;                                  // what they export
  Config cfg;
  Profile profile;
  struct {
    size_t functions = 0, calls = 0, guards = 0, cached = 0;
  } tiers;
  std::shared_ptr<Chunk> arena;                 // of pathb_jit_auto's code
  uint32_t serials = 0;                         // the images so far
  size_t saved = 0;                             // the tiers' files since the cache was last trimmed
  // pathb_jit_osr: the continuations by the function's record and the block; code 0: there is none, and nothing is tried again
  struct Cont {
    uint64_t code = 0;
    bool asked = false;    // of the helper, which has not made it yet
    Image *image = nullptr;
    std::string function;
  };
  std::map<std::pair<uint64_t, long long>, Cont> conts;
  int osr = -1;            // the size that their calls are inlined up to
  size_t made = 0, refused = 0, entered = 0;
  // The code calls the library when a count runs out at a loop, in any thread: what changes the context holds the lock, and BUSY says that
  // the thread which holds it is in the middle of a change (the code that it runs then, a constructor, is not given a continuation).
  pthread_mutex_t lock;
  int busy = 0;
  PathbJit() {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&lock, &a);
    pthread_mutexattr_destroy(&a);
  }
  ~PathbJit() { pthread_mutex_destroy(&lock); }
  std::string error, dir;
  size_t functions = 0;
  int threads = 0, gdb = -1;
  bool cached = false, begun = false, ended = false;
  char dso = 0;   // its address is the module's identity for __cxa_atexit
};

namespace {
// pathb_jit_auto: the counts' period, the size of what is inlined, and at most so many functions and continuations (each is some memory of its own)
constexpr long long AutoPeriod = 10000;
constexpr int AutoSize = 24;
constexpr size_t AutoMost = 1 << 16;

std::unique_ptr<Image> image(PathbJit *j) {
  auto im = std::make_unique<Image>();
  im->serial = ++j->serials;
  im->dso = &im->handle;
  im->profile = &j->profile;
  return im;
}
struct Locked {
  PathbJit *j;
  explicit Locked(PathbJit *x) : j(x) {
    pthread_mutex_lock(&j->lock);
    j->busy++;
  }
  ~Locked() {
    j->busy--;
    pthread_mutex_unlock(&j->lock);
  }
};
template <class F> int guarded(PathbJit *j, F f) {
  Locked locked(j);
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
      for (const auto &r : im.records) j->profile.functions.emplace(r.record, Profile::Counted{r.name, &im, r.unit});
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
    for (const auto &r : im.records) j->profile.functions.erase(r.record);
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

// Whether the unit has only code of functions that IM alone knows: continuations, or functions compiled again that IM does not export. It goes with IM.
bool part(const Image &o, const Image &im) {
  if (&o == &im || o.origin != &im) return false;
  return o.cont || (!o.replaces.empty() && std::all_of(o.replaces.begin(), o.replaces.end(), [](const auto &r) { return is_local(r.first); }));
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
    if (const Image *o = j->added[k].get(); o && o != &im && !part(*o, im) && std::find(o->uses.begin(), o->uses.end(), &im) != o->uses.end())
      return "unit " + std::to_string(k + 1) + " uses what it defines";   // (those of its own functions go with it)
  return {};
}
// Whether no other unit can name anything of the unit, and no slot has its code but those of its own functions (Config::all).
bool gone(PathbJit *j, const Image &im) {
  size_t own = 0;
  for (const Image::Export &e : im.exports) {
    if (!e.local) return false;
    const auto it = j->names.find(e.name);
    own += it != j->names.end() && it->second.owner == &im && it->second.body == &im;
  }
  return im.bodies == own;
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
  // the continuations of its functions and those of its own that were compiled again first, and what is known of the continuations of its records
  for (std::unique_ptr<Image> &o : j->added)
    if (o && part(*o, *im)) drop(j, o);
  for (auto it = j->conts.begin(); it != j->conts.end();) {
    const bool own = it->second.image == im.get() || (it->first.first >= (uint64_t)im->mem && it->first.first < (uint64_t)im->mem + im->len);
    it = own ? j->conts.erase(it) : std::next(it);
  }
  forget(j, *im);
  __cxa_finalize(im->dso);   // (what its code registered, whether or not it had constructors)
  im.reset();
}

// Whether a continuation is the one that frames are still given.
bool current(PathbJit *j, const Image &im) {
  for (const auto &c : j->conts)
    if (c.second.image == &im) return true;
  return false;
}

// What was read of the text of the unit UNIT of IM.
const Source &source(Image &im, uint32_t unit) {
  if (im.read.size() < im.sources.size()) im.read.resize(im.sources.size());
  if (!im.read[unit]) im.read[unit] = std::make_unique<Source>(source(im.sources[unit]));
  return *im.read[unit];
}

// What pathb_jit_tier and pathb_jit_osr know of a function of the unit UNIT of FROM before they compile it again.
void known(PathbJit *j, Image &from, uint32_t unit, int size, Tier &t) {
  // what its indirect calls called
  const auto &own = from.locals[unit];
  if (const auto r = own.find(ProfPrefix + t.function); r != own.end() && size > 0) {
    const Record *rec = (const Record *)r->second;
    for (size_t k = 0; k < rec->sites; k++) {
      const uint64_t callee = (uint64_t)__atomic_load_n(&rec->site[k].callee, __ATOMIC_RELAXED);
      t.sites.emplace_back();
      if (!callee || rec->site[k].changes != 1) continue;
      for (const auto &l : own)   // a function of the unit: its own, or one that it exports
        if (l.second == callee) t.sites.back().push_back(l.first);
      if (const char *e = t.sites.back().empty() ? pathb_jit_name(j, (void *)callee) : nullptr) t.sites.back().push_back(e);
      std::sort(t.sites.back().begin(), t.sites.back().end());
    }
  }
  for (const std::string &e : source(from, unit).exported) {
    const auto it = j->names.find(e);
    if (it == j->names.end() || !it->second.slot || it->second.source != &from || it->second.unit != unit) t.changed.push_back(e);
  }
}

// The function alone as a unit, loaded: the marks are of the unit's text.
// With a cache its code comes from there when the same function was compiled again for the same reasons: a file for each. The directory is trimmed
// after some of them and when the context goes, as that reads all of it.
std::unique_ptr<Image> again(PathbJit *j, Image &from, uint32_t unit, Tier &t) {
  Config cfg = j->cfg;
  cfg.profile = 0;
  const Source &src = source(from, unit);
  Marks m;
  m.weak = src.weak;
  m.weak.erase(t.function);   // (the function's own definition here is not a second one that gives way)
  for (;;) {
    Tier made = t;
    std::vector<Object> o(1);
    std::string key;
    if (!j->dir.empty()) key = cache_key(src.digest, made.key(cfg));
    if (!key.empty() && cache_load(j->dir, key, o[0], made)) j->tiers.cached++;
    else {
      o[0] = tier(from.sources[unit], src, made, cfg);
      if (!key.empty()) {
        cache_save(j->dir, key, o[0], made);
        if (++j->saved >= 256) cache_trim(j->dir.c_str(), 0, nullptr), j->saved = 0;
      }
    }
    std::unique_ptr<Image> im = image(j);
    im->origin = &from, im->origin_unit = unit;
#if !defined __APPLE__   // (no page is writable and executable there)
    if (j->profile.automatic) im->arena = &j->arena;
#endif
    try {
      load(*im, o, 1, m, j->gdb < 0 ? gdb_wanted() : j->gdb != 0, &j->names, j->cfg.slots);
      im->inlined = made.inlined;
      t = std::move(made);
      if (std::find(im->uses.begin(), im->uses.end(), &from) == im->uses.end() && &from != j->image.get()) im->uses.push_back(&from);
      return im;
    } catch (const NoSlotCalls &) {
      if (!cfg.slotcalls) throw;
      cfg.slotcalls = false;
    }
  }
}

// The function of the slot N is compiled again, and the slot gets that code. The unit's number.
int tiered(PathbJit *j, const std::string &function, const Name &n, int size) {
  Image &from = *n.source;
  if (n.unit >= from.sources.size()) throw Failed("the IL of " + function + " is not kept (pathb_jit_profile before its unit)");
  Tier t;
  t.function = function;
  t.size = size > 0 ? (size_t)size : 0;
  known(j, from, n.unit, size, t);
  std::unique_ptr<Image> im = again(j, from, n.unit, t);
  j->tiers.calls += t.calls, j->tiers.guards += t.guards;
  j->tiers.functions++;
  return install(j, std::move(im));
}

// ---- pathb_jit_auto

// The function whose count ran out is compiled again. False: another thread is at a change of the context, or this one is in the middle of one.
// WAIT: for that thread (the helper).
bool hotter(PathbJit *j, void *record, bool wait) {
  if (wait ? pthread_mutex_lock(&j->lock) : pthread_mutex_trylock(&j->lock)) return false;
  const bool free = !j->busy;
  if (free && !j->ended) {
    j->busy++;
    cg::Heap heap;
    try {
      Profile::Counted fn;
      pthread_mutex_lock(&j->profile.lock);
      if (const auto f = j->profile.functions.find((uint64_t)record); f != j->profile.functions.end()) fn = f->second;
      pthread_mutex_unlock(&j->profile.lock);
      if (!fn.name.empty()) {
        auto n = j->names.find(local_name(*fn.image, fn.unit, fn.name));
        if (n == j->names.end()) n = j->names.find(fn.name);
        // (not: old code, code that another unit's stands for, and what was compiled again before)
        if (n != j->names.end() && n->second.slot && n->second.source == fn.image && n->second.unit == fn.unit && n->second.body == fn.image && j->tiers.functions + j->made < AutoMost)
          tiered(j, fn.name, n->second, AutoSize);
      }
    } catch (const std::exception &e) {
      if (const char *d = getenv("PATHB_JIT_DEBUG"); d && *d) fprintf(stderr, "pathb-jit: not compiled again: %s\n", e.what());
    }
    j->busy--;
  }
  pthread_mutex_unlock(&j->lock);
  return free;
}
// The continuation of the function with RECORD at BLOCK, which C gets; without one its code stays 0. The context is locked, and busy.
void make(PathbJit *j, void *record, long long block, PathbJit::Cont &c) {
  c.asked = false;
  try {
    Profile::Counted fn;
    pthread_mutex_lock(&j->profile.lock);
    if (const auto f = j->profile.functions.find((uint64_t)record); f != j->profile.functions.end()) fn = f->second;
    pthread_mutex_unlock(&j->profile.lock);
    if (fn.name.empty() || fn.unit >= fn.image->sources.size()) throw Failed("the IL is not kept");
    if (j->profile.automatic && j->tiers.functions + j->made >= AutoMost) throw Failed("there are too many");
    Tier t;
    t.function = fn.name, t.size = (size_t)j->osr, t.block = (int32_t)block;
    known(j, *fn.image, fn.unit, j->osr, t);
    const auto n = j->names.find(fn.name);
    t.self = n != j->names.end() && n->second.source == fn.image && n->second.unit == fn.unit;
    std::unique_ptr<Image> im = again(j, *fn.image, fn.unit, t);
    im->cont = true;
    const auto at = im->locals[0].find(t.symbol);
    if (at == im->locals[0].end()) throw Failed("no continuation in its unit");
    const uint64_t code = at->second;
    Image *in = im.get();
    install(j, std::move(im));
    c.code = code, c.image = in, c.function = fn.name;
    j->tiers.calls += t.calls, j->tiers.guards += t.guards;
    j->made++;
  } catch (const std::exception &e) {
    j->refused++;
    if (const char *d = getenv("PATHB_JIT_DEBUG"); d && *d) fprintf(stderr, "pathb-jit: no continuation: %s\n", e.what());
  }
}

// ---- the thread of pathb_jit_auto

pthread_mutex_t running = PTHREAD_MUTEX_INITIALIZER;   // of the list
Helper *helpers;

void *help(void *p) {
  PathbJit *j = (PathbJit *)p;
  Helper &h = j->helper;
  pthread_mutex_lock(&h.lock);
  for (;;) {
    while (!h.stop && h.jobs.empty()) pthread_cond_wait(&h.more, &h.lock);
    if (h.stop) break;
    const Helper::Job job = h.jobs.front();
    h.jobs.pop_front();
    pthread_mutex_unlock(&h.lock);
    if (job.block < 0) hotter(j, job.record, true);
    else {
      Locked locked(j);
      cg::Heap heap;
      // (no entry any more: the function's unit went meanwhile)
      if (const auto it = j->conts.find({(uint64_t)job.record, job.block}); it != j->conts.end() && it->second.asked) make(j, job.record, job.block, it->second);
    }
    pthread_mutex_lock(&h.lock);
  }
  pthread_mutex_unlock(&h.lock);
  return nullptr;
}

// The thread ends after what it is at. (Not under the context's lock, which it may wait for)
void stop(Helper &h) {
  pthread_mutex_lock(&h.lock);
  const bool join = h.started && h.process == getpid();
  h.stop = true, h.started = false;
  pthread_cond_signal(&h.more);
  pthread_mutex_unlock(&h.lock);
  if (!join) return;
  pthread_join(h.thread, nullptr);
  pthread_mutex_lock(&running);
  for (Helper **p = &helpers; *p; p = &(*p)->next)
    if (*p == &h) {
      *p = h.next;
      break;
    }
  pthread_mutex_unlock(&running);
}
// At the exit no thread may be compiling: the tables that it reads go.
void stopall() {
  for (;;) {
    pthread_mutex_lock(&running);
    Helper *h = helpers;
    pthread_mutex_unlock(&running);
    if (!h || h->process != getpid()) return;
    stop(*h);
  }
}

// False: there is no thread (any more).
bool ask(PathbJit *j, void *record, long long block) {
  Helper &h = j->helper;
  if (h.process && h.process != getpid()) return false;
  pthread_mutex_lock(&h.lock);
  bool ok = !h.stop;
  if (ok && !h.started) {
    // (the process's signal handlers do not run in it)
    static const int once = atexit(stopall);
    (void)once;
    sigset_t every, before;
    sigfillset(&every);
    pthread_sigmask(SIG_SETMASK, &every, &before);
    ok = !pthread_create(&h.thread, nullptr, help, j);
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    if (ok) {
      h.started = true, h.process = getpid();
      pthread_mutex_lock(&running);
      h.next = helpers, helpers = &h;
      pthread_mutex_unlock(&running);
    } else
      h.stop = true;
  }
  if (ok) try {
      h.jobs.push_back({record, block});
      pthread_cond_signal(&h.more);
    } catch (const std::bad_alloc &) {
      ok = false;
    }
  pthread_mutex_unlock(&h.lock);
  return ok;
}

long long automatic(void *context, void *record) {
  PathbJit *j = (PathbJit *)context;
  if (j->helper.wanted) return ask(j, record, -1), 0;
  return hotter(j, record, false) ? 0 : j->cfg.profile;
}

// pathb_jit_osr: the code of the continuation of the function with RECORD at BLOCK, made when it is asked for first. Null: the frame stays where
// it is, and its count is what the record has then.
void *continuation(void *context, void *record, long long block) {
  PathbJit *j = (PathbJit *)context;
  Record *r = (Record *)record;
  const long long retry = j->cfg.profile > 0 ? j->cfg.profile : 1000;
  auto later = [&]() -> void * {
    __atomic_store_n(&r->count, retry, __ATOMIC_RELAXED);
    return nullptr;
  };
  // pathb_jit_auto: the record has the count that the frame was entered with, which its loops used up. When that was little, the function is entered
  // often and its loops are short: the function gets new code, and a continuation is made if this frame uses up another count.
  if (j->profile.automatic && __atomic_load_n(&r->count, __ATOMIC_RELAXED) < retry / 2) return j->profile.automatic(j, record), later();
  if (pthread_mutex_trylock(&j->lock)) return later();   // (a change is under way: the loop asks again)
  uint64_t code = 0;
  bool answered = false;   // there is none
  if (!j->busy && j->osr >= 0 && !j->ended) {
    j->busy++;
    cg::Heap heap;
    try {
      const auto key = std::make_pair((uint64_t)record, block);
      auto it = j->conts.find(key);
      if (it == j->conts.end()) {
        it = j->conts.emplace(key, PathbJit::Cont()).first;
        if (j->helper.wanted) it->second.asked = ask(j, record, block);
        else make(j, record, block, it->second);
      }
      code = it->second.code;
      answered = !code && !it->second.asked;
      if (code) j->entered++;
    } catch (...) {
    }
    j->busy--;
  }
  pthread_mutex_unlock(&j->lock);
  if (code) {   // the frame leaves; the function itself is asked for at its next entry
    __atomic_store_n(&r->count, 1, __ATOMIC_RELAXED);
    return (void *)code;
  }
  if (!answered) return later();
  pathb_jit_hot_(record);   // as at an entry: the host is told, and gives the next count
  return nullptr;
}
}  // namespace

extern "C" void *pathb_jit_osr_(void *record, long long block) {
  Profile *p = ((Record *)record)->profile;
  if (p && p->osr) return p->osr(p->context, record, block);
  pathb_jit_hot_(record);
  return nullptr;
}

// A count ran out. It is set high first: the other threads go on, and the function may be this one again.
extern "C" void pathb_jit_hot_(void *record) {
  Record *r = (Record *)record;
  Profile *p = r->profile;
  __atomic_store_n(&r->count, INT64_MAX, __ATOMIC_RELAXED);
  if (p && p->automatic) {
    if (const long long next = p->automatic(p->context, record); next > 0) __atomic_store_n(&r->count, next, __ATOMIC_RELAXED);
    return;
  }
  if (!p || !p->hot) return;
  std::string name;
  pthread_mutex_lock(&p->lock);
  try {
    if (auto it = p->functions.find((uint64_t)record); it != p->functions.end()) name = it->second.name;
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
    std::unique_ptr<Image> im = image(j);
    im->dso = &j->dso;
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
  Locked locked(j);
  for (const auto &n : j->names)
    if (!n.second.tls && n.second.addr == (uint64_t)address && !is_local(n.first)) return n.first.c_str();
  return nullptr;
}

void pathb_jit_osr(PathbJit *j, int size) {
  if (j->image || !j->units.empty()) return;
  j->osr = size < 0 ? -1 : size;
  j->cfg.osr = size >= 0;
  j->profile.osr = continuation, j->profile.context = j;
}

void pathb_jit_osr_stats(PathbJit *j, size_t *made, size_t *refused, size_t *entered) {
  Locked locked(j);
  if (made) *made = j->made;
  if (refused) *refused = j->refused;
  if (entered) *entered = j->entered;
}

int pathb_jit_auto(PathbJit *j, int thread) {
  return guarded(j, [&] {
    if (j->image || !j->units.empty()) throw Failed("pathb_jit_auto after a unit");
    pathb_jit_slots(j, 2);
    pathb_jit_profile(j, AutoPeriod, PATHB_JIT_LOOPS | PATHB_JIT_SITES, nullptr, nullptr);
    pathb_jit_osr(j, AutoSize);
    j->profile.automatic = automatic;
    j->helper.wanted = thread != 0;
  });
}

void pathb_jit_slots(PathbJit *j, int on) {
  if (!j->image && j->units.empty()) j->cfg.slots = j->cfg.slotcalls = on != 0, j->cfg.all = on == 2;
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
      im = image(j);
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
      // (and no frame of the old code is given a continuation any more, nor one that has the function's old code inside)
      for (auto c = j->conts.begin(); c != j->conts.end();) {
        const Image *of = c->second.image;
        const bool old = of && (c->second.function == r.first || std::find(of->inlined.begin(), of->inlined.end(), r.first) != of->inlined.end());
        c = old ? j->conts.erase(c) : std::next(c);
      }
      // What has the function's old code inside is not the function's code any more: the slot goes back to the code as the IL said it last.
      for (std::unique_ptr<Image> &t : j->added)
        if (t && t.get() != &i && std::find(t->inlined.begin(), t->inlined.end(), r.first) != t->inlined.end())
          for (const auto &of : t->replaces)
            if (Name &f = j->names.find(of.first)->second; f.body == t.get()) {
              code(f, f.source, f.code);
              if (j->profile.automatic)   // (its count ran out)
                for (const auto &c : f.source->records)
                  if (c.unit == f.unit && (c.name == of.first || (is_local(of.first) && local_name(*f.source, c.unit, c.name) == of.first)))
                    __atomic_store_n(&((Record *)c.record)->count, j->cfg.profile, __ATOMIC_RELAXED);
            }
    }
  });
  return id;
}

int pathb_jit_tier(PathbJit *j, const char *function, int size) {
  int id = -1;
  guarded(j, [&] {
    auto name = j->image && !j->ended ? j->names.find(function) : j->names.end();
    // (one that a unit does not export: of the link's units first, then of the later ones, as pathb_jit_sym)
    for (size_t k = 0; j->cfg.all && j->image && !j->ended && name == j->names.end() && k <= j->added.size(); k++)
      if (const Image *im = k ? j->added[k - 1].get() : j->image.get())
        for (uint32_t u = 0; u < im->locals.size() && name == j->names.end(); u++) name = j->names.find(local_name(*im, u, function));
    if (name == j->names.end() || !name->second.slot) throw Failed(std::string("no function ") + function + " with a slot");
    id = tiered(j, function, name->second, size);
  });
  return id;
}

size_t pathb_jit_tier_cached(PathbJit *j) {
  Locked locked(j);
  return j->tiers.cached;
}

void pathb_jit_tier_stats(PathbJit *j, size_t *functions, size_t *calls, size_t *guards) {
  Locked locked(j);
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
  Locked locked(j);
  cg::Heap heap;
  for (bool more = true; more;) {   // (again: one that only a unit that went has used)
    more = false;
    for (std::unique_ptr<Image> &im : j->added)
      if (im && gone(j, *im) && !source(j, *im) && !(im->cont && current(j, *im)) && held(j, *im).empty()) drop(j, im), n++, more = true;
  }
  while (!j->added.empty() && !j->added.back()) j->added.pop_back();   // (the numbers of the last ones are given again)
  return n;
}

size_t pathb_jit_units(PathbJit *j, size_t *bytes) {
  Locked locked(j);
  size_t n = 0, b = j->image ? j->image->len : 0;
  for (const std::unique_ptr<Image> &im : j->added)
    if (im) n++, b += im->len;
  if (bytes) *bytes = b;
  return n;
}

void *pathb_jit_sym(PathbJit *j, const char *name) {
  Locked locked(j);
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
  Locked locked(j);
  if (!j->image || j->begun) return;
  j->begun = true;
  begin(j, *j->image);
  for (std::unique_ptr<Image> &im : j->added)
    if (im) begin(j, *im);
}

int pathb_jit_fini(PathbJit *j) {
  if (j->helper.wanted) stop(j->helper);
  Locked locked(j);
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
  if (j->saved) pathb_jit_cache_trim(j->dir.c_str(), 0);
  delete j;
}

}  // extern "C"
