// nfceval's jit route (docs/notes/eval.md, "In process"): the snippet's IL, which the nfcxx driver writes in a child process
// (NFCXX_PATHB_IL=1), is compiled to machine code in this process by tools/pathb-jit, with no assembler, linker, shared object or
// dlopen of the code. Header only and without C++ exceptions, like nfceval_build.hpp.
//
// The compiler is reached one of two ways:
// - by default, dlopen of build/pathb-jit/libpathb-jit.so (scripts/pathb-jit.rb; it exports pathb_jit_* and GDB's __jit_debug_*), found from
//   Engine::set_jit_lib, $NFCEVAL_JIT_LIB, -DNFCEVAL_JIT_DEFAULT_LIB="path", <repo>/build/pathb-jit/libpathb-jit.so, or
//   "libpathb-jit.so" on the loader's path. A host needs nothing at build time, and a host that never asks for the route never loads it;
// - with -DNFCEVAL_JIT_STATIC, the host links build/pathb-jit/libpathb-jit.a (and -ldl -lpthread) and the calls are direct.
#pragma once
#include <dlfcn.h>
#include <pthread.h>

#include <cerrno>
#include <cstddef>
#include <string>

#include "nfceval_build.hpp"

#ifdef NFCEVAL_JIT_STATIC
extern "C" {
struct PathbJit;
PathbJit* pathb_jit_new(void);
int pathb_jit_add_il(PathbJit*, const char*, const char*, std::size_t);
int pathb_jit_link(PathbJit*);
void* pathb_jit_sym(PathbJit*, const char*);
void pathb_jit_init(PathbJit*);
int pathb_jit_fini(PathbJit*);
int pathb_jit_cache(PathbJit*, const char*);
std::size_t pathb_jit_functions(PathbJit*, int*);
const char* pathb_jit_error(PathbJit*);
void pathb_jit_free(PathbJit*);
void pathb_jit_slots(PathbJit*, int);
void pathb_jit_profile(PathbJit*, long long, int, long long (*)(void*, const char*, const void*, std::size_t), void*);
int pathb_jit_tier(PathbJit*, const char*, int);
void pathb_jit_tier_stats(PathbJit*, std::size_t*, std::size_t*, std::size_t*);
}
#endif

namespace nfceval {
namespace jit {

// The library's entry points (tools/pathb-jit/pathb-jit.h), with the context as void*.
struct Api {
  void* (*make)();
  int (*add_il)(void*, const char*, const char*, std::size_t);
  int (*link)(void*);
  void* (*sym)(void*, const char*);
  void (*init)(void*);
  int (*fini)(void*);
  int (*cache)(void*, const char*);
  std::size_t (*functions)(void*, int*);
  const char* (*error)(void*);
  void (*release)(void*);
  // The adaptive mode's ("Adaptive" in eval.md): null in a library from before it had them, and then the mode is off.
  void (*slots)(void*, int);
  void (*profile)(void*, long long, int, long long (*)(void*, const char*, const void*, std::size_t), void*);
  int (*tier)(void*, const char*, int);
  void (*tier_stats)(void*, std::size_t*, std::size_t*, std::size_t*);
  bool adaptive() const { return slots && profile && tier && tier_stats; }
};

// Guards api(). (Contexts need no lock: each engine uses its own.)
inline pthread_mutex_t& lock() {
  static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
  return m;
}

struct Locked {
  Locked() { pthread_mutex_lock(&lock()); }
  ~Locked() { pthread_mutex_unlock(&lock()); }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;
};

// The library to dlopen when none is named: the environment's, the compiled-in default, else <repo>/build/pathb-jit/libpathb-jit.so from
// ANCHOR_FILE (the caller's __FILE__, as build::default_driver), else the bare name for the loader's search path.
inline std::string default_lib(const char* anchor_file, const char* compiled_in = nullptr) {
  if (const char* e = std::getenv("NFCEVAL_JIT_LIB")) {
    if (*e) return e;
  }
  if (compiled_in && build::file_exists(compiled_in)) return compiled_in;
  std::string f = build::repo_root_of(anchor_file);
  if (!f.empty() && build::file_exists(f + "/build/pathb-jit/libpathb-jit.so")) return f + "/build/pathb-jit/libpathb-jit.so";
  return "libpathb-jit.so";
}

// What Path B's code needs at run time besides the host, made global so that dlsym finds it: libstdc++, on macOS libc++ (a C++ host has it already),
// libatomic, and Path B's support library (long double, __int128: libnfcxxld.so next to LIB). Each is optional: code that needs a
// missing one fails to link with "undefined symbol".
inline void load_runtime(const std::string& lib) {
#ifdef __APPLE__
  ::dlopen("/usr/lib/libc++.1.dylib", RTLD_NOW | RTLD_GLOBAL);
#else
  ::dlopen("libstdc++.so.6", RTLD_NOW | RTLD_GLOBAL);
  ::dlopen("libatomic.so.1", RTLD_NOW | RTLD_GLOBAL);
#endif
  std::size_t s = lib.rfind('/');
  std::string ld = (s == std::string::npos ? std::string() : lib.substr(0, s + 1)) + "libnfcxxld.so";
  if (s != std::string::npos && build::file_exists(ld)) ::dlopen(ld.c_str(), RTLD_NOW | RTLD_GLOBAL);
}

// The entry points, loaded once per process (from LIB on the first call; later calls get the same ones whatever they name).
// Null with *ERR set when the library cannot be loaded. Call with the lock held.
inline const Api* api(const std::string& lib, std::string* err) {
  static Api a;
  static bool ok = false;
  if (ok) return &a;
#ifdef NFCEVAL_JIT_STATIC
  (void)lib;
  (void)err;
  a.make = reinterpret_cast<void* (*)()>(&pathb_jit_new);
  a.add_il = reinterpret_cast<int (*)(void*, const char*, const char*, std::size_t)>(&pathb_jit_add_il);
  a.link = reinterpret_cast<int (*)(void*)>(&pathb_jit_link);
  a.sym = reinterpret_cast<void* (*)(void*, const char*)>(&pathb_jit_sym);
  a.init = reinterpret_cast<void (*)(void*)>(&pathb_jit_init);
  a.fini = reinterpret_cast<int (*)(void*)>(&pathb_jit_fini);
  a.cache = reinterpret_cast<int (*)(void*, const char*)>(&pathb_jit_cache);
  a.functions = reinterpret_cast<std::size_t (*)(void*, int*)>(&pathb_jit_functions);
  a.error = reinterpret_cast<const char* (*)(void*)>(&pathb_jit_error);
  a.release = reinterpret_cast<void (*)(void*)>(&pathb_jit_free);
  a.slots = reinterpret_cast<void (*)(void*, int)>(&pathb_jit_slots);
  a.profile = reinterpret_cast<void (*)(void*, long long, int, long long (*)(void*, const char*, const void*, std::size_t), void*)>(&pathb_jit_profile);
  a.tier = reinterpret_cast<int (*)(void*, const char*, int)>(&pathb_jit_tier);
  a.tier_stats = reinterpret_cast<void (*)(void*, std::size_t*, std::size_t*, std::size_t*)>(&pathb_jit_tier_stats);
  load_runtime(std::string());
#else
  // RTLD_LOCAL: the library exports nothing the host could need. Never closed.
  void* h = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    const char* e = ::dlerror();
    *err = "cannot load the JIT (" + lib + "; build it with scripts/pathb-jit.rb, or set NFCEVAL_JIT_LIB): " + (e ? e : "?");
    return nullptr;
  }
  struct Entry {
    const char* name;
    void** slot;
  } entries[] = {
      {"pathb_jit_new", reinterpret_cast<void**>(&a.make)},
      {"pathb_jit_add_il", reinterpret_cast<void**>(&a.add_il)},
      {"pathb_jit_link", reinterpret_cast<void**>(&a.link)},
      {"pathb_jit_sym", reinterpret_cast<void**>(&a.sym)},
      {"pathb_jit_init", reinterpret_cast<void**>(&a.init)},
      {"pathb_jit_fini", reinterpret_cast<void**>(&a.fini)},
      {"pathb_jit_cache", reinterpret_cast<void**>(&a.cache)},
      {"pathb_jit_functions", reinterpret_cast<void**>(&a.functions)},
      {"pathb_jit_error", reinterpret_cast<void**>(&a.error)},
      {"pathb_jit_free", reinterpret_cast<void**>(&a.release)},
  };
  for (const Entry& en : entries) {
    if (!(*en.slot = ::dlsym(h, en.name))) {
      *err = lib + " has no " + en.name;
      ::dlclose(h);
      return nullptr;
    }
  }
  a.slots = reinterpret_cast<void (*)(void*, int)>(::dlsym(h, "pathb_jit_slots"));
  a.profile = reinterpret_cast<void (*)(void*, long long, int, long long (*)(void*, const char*, const void*, std::size_t), void*)>(
      ::dlsym(h, "pathb_jit_profile"));
  a.tier = reinterpret_cast<int (*)(void*, const char*, int)>(::dlsym(h, "pathb_jit_tier"));
  a.tier_stats = reinterpret_cast<void (*)(void*, std::size_t*, std::size_t*, std::size_t*)>(::dlsym(h, "pathb_jit_tier_stats"));
  load_runtime(lib);
#endif
  ok = true;
  return &a;
}

// The adaptive mode of one snippet (Engine::set_jit_adapt): its functions count their entries and the rounds of their loops, and one whose
// count runs out is compiled again by the library, with the small functions that it calls inlined and a test for the one callee of a call
// through a pointer (pathb_jit_tier). The library calls hot in the thread that runs the code, which need not be the engine's (a thread that
// the snippet started, a callback that it left in the host): the lock keeps the context to one thread at a time, and a thread that finds it
// taken asks again later.
struct Adapt {
  const Api* api = nullptr;
  void* ctx = nullptr;
  long long period = 0;  // entries and rounds until a function is hot
  int size = 0;          // pathb_jit_tier's: the instructions of a function that is inlined
  bool ready = false;    // the constructors have run (Path B's code may call the context only from then on)
  std::string entry;     // not compiled again: all of it is under a `try`, where nothing is inlined, and it runs once for each eval
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
};

inline long long hot(void* user, const char* function, const void*, std::size_t) {
  Adapt* ad = static_cast<Adapt*>(user);
  if (ad->entry == function) return 0;  // (new code would be the same without its six instructions of counting, for a third of a millisecond)
  if (!__atomic_load_n(&ad->ready, __ATOMIC_ACQUIRE) || pthread_mutex_trylock(&ad->lock) != 0) return ad->period;
  int e = errno;  // the snippet's, which has called nothing here that could set it
  ad->api->tier(ad->ctx, function, ad->size);  // refused (a function that has no slot): it keeps its code, and is not asked again
  errno = e;
  pthread_mutex_unlock(&ad->lock);
  return 0;
}

// Every function of the unit exported: the library gives a slot, and with it new code, to exported functions only, and a snippet's own
// functions (those of the prelude, the body) are static. A context has one unit, so the names clash with nothing.
inline void export_all(std::string* il) {
  if (il->compare(0, 9, "function ") == 0) il->insert(0, "export ");
  for (std::size_t at = 0; (at = il->find("\nfunction ", at)) != std::string::npos; at += 10) il->insert(at + 1, "export ");
}

// One snippet's code: a context of the library. It is freed only by release (Engine::forget, set_max_loaded): once the code has run, it
// may have registered exit handlers (its static destructors, through init and __cxa_atexit) or left pointers to its code in the host (a
// vtable, a function pointer), so by default the code stays until the process exits, as a dlopen'd object that is never dlclosed.
struct Unit {
  void* ctx = nullptr;
  void* entry = nullptr;
  std::size_t from_cache = 0, compiled = 0;  // functions: taken from the code cache, compiled
  Adapt* adapt = nullptr;                    // the adaptive mode, when the unit was loaded with it
};

// How many of the unit's functions were compiled again.
inline std::size_t tiered(const Api& a, const Unit& u) {
  std::size_t n = 0;
  if (u.adapt) {
    pthread_mutex_lock(&u.adapt->lock);
    a.tier_stats(u.ctx, &n, nullptr, nullptr);
    pthread_mutex_unlock(&u.adapt->lock);
  }
  return n;
}

// Compiles IL (named NAME in messages) and finds ENTRY in it, with a code cache in CODE_CACHE ("" for none). The static constructors have
// run when this returns true. Otherwise *ERR says why. PERIOD above 0: in the adaptive mode (when the library has it), with SIZE for
// pathb_jit_tier.
inline bool load(const Api& a, const std::string& il, const std::string& name, const std::string& code_cache, const char* entry, Unit* u,
                 std::string* err, long long period = 0, int size = 0) {
  void* q = a.make();
  if (!q) {
    *err = "jit: no memory";
    return false;
  }
  Adapt* ad = nullptr;
  std::string all;
  if (period > 0 && a.adaptive()) {
    ad = new Adapt;
    ad->api = &a, ad->ctx = q, ad->period = period, ad->size = size, ad->entry = entry;
    a.slots(q, 1);
    a.profile(q, period, 3 /* PATHB_JIT_LOOPS | PATHB_JIT_SITES */, &hot, ad);
    all = il;
    export_all(&all);
  }
  const std::string& text = ad ? all : il;
  void* e = nullptr;
  if (!code_cache.empty() && a.cache(q, code_cache.c_str()) != 0) *err = "jit: cannot use the code cache " + code_cache;
  else if (a.add_il(q, name.c_str(), text.data(), text.size()) != 0 || a.link(q) != 0) *err = std::string("jit: ") + a.error(q);
  else if (!(e = a.sym(q, entry))) *err = "jit: the code has no " + std::string(entry);
  if (!e) {
    a.release(q);  // nothing of it has run
    delete ad;
    return false;
  }
  a.init(q);
  if (ad) __atomic_store_n(&ad->ready, true, __ATOMIC_RELEASE);
  int cached = 0;
  std::size_t n = a.functions(q, &cached);
  (cached ? u->from_cache : u->compiled) = n;
  u->ctx = q;
  u->entry = e;
  u->adapt = ad;
  return true;
}

// Runs the unit's destructors and frees its code, as a dlclose would. The caller promises that nothing points into the code or its data
// any more. False, with *ERR saying why, when the library keeps it (its code imports atexit or a thread_local destructor): then it stays.
inline bool release(const Api& a, Unit* u, std::string* err) {
  if (a.fini(u->ctx) != 0) {
    *err = std::string("jit: ") + a.error(u->ctx);
    return false;
  }
  a.release(u->ctx);
  delete u->adapt;  // (no thread is in the code, so none is in hot)
  u->adapt = nullptr;
  u->ctx = nullptr;
  u->entry = nullptr;
  return true;
}

}  // namespace jit
}  // namespace nfceval
