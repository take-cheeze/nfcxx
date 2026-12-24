// nfceval's qbemir route (docs/notes/eval.md, "In process through qbemir"): the snippet's QBE IL, which the nfcxx driver writes in
// a child process (NFCXX_PATHB_IL=1), is compiled to machine code in this process by qbemir (tools/qbe-mir, MIR), with no
// assembler, linker, shared object or dlopen of the code. Header only and without C++ exceptions, like nfceval_build.hpp.
//
// qbemir is reached one of two ways:
// - by default, dlopen of build/qbe-mir/libqbemir.so (scripts/setup-qbe-mir.sh; it exports only qbemir_*), found from
//   Engine::set_qbemir_lib, $NFCEVAL_QBEMIR_LIB, -DNFCEVAL_QBEMIR_DEFAULT_LIB="path", <repo>/build/qbe-mir/libqbemir.so, or
//   "libqbemir.so" on the loader's path. A host needs nothing at build time, and a host that never asks for the route never loads it;
// - with -DNFCEVAL_QBEMIR_STATIC, the host links build/qbe-mir/libqbemir.a (and -ldl -lm -lpthread) and the calls are direct.
#pragma once
#include <dlfcn.h>
#include <pthread.h>

#include <cstddef>
#include <string>

#include "nfceval_build.hpp"

#ifdef NFCEVAL_QBEMIR_STATIC
extern "C" {
struct QbeMir;
QbeMir* qbemir_new(int);
int qbemir_add_il(QbeMir*, const char*, const char*, std::size_t);
int qbemir_link(QbeMir*, int);
void* qbemir_sym(QbeMir*, const char*);
void qbemir_init(QbeMir*);
int qbemir_fini(QbeMir*);
int qbemir_cache(QbeMir*, const char*);
int qbemir_cache_save(QbeMir*);
void qbemir_cache_stats(QbeMir*, std::size_t*, std::size_t*);
const char* qbemir_error(QbeMir*);
void qbemir_free(QbeMir*);
}
#endif

namespace nfceval {
namespace jit {

// qbemir's entry points (qbemir.h), with the context as void*.
struct Api {
  void* (*make)(int);
  int (*add_il)(void*, const char*, const char*, std::size_t);
  int (*link)(void*, int);
  void* (*sym)(void*, const char*);
  void (*init)(void*);
  int (*fini)(void*);  // null: a libqbemir.so from before qbemir_fini (Engine::forget then keeps the code)
  int (*cache)(void*, const char*);
  int (*cache_save)(void*);
  void (*cache_stats)(void*, std::size_t*, std::size_t*);
  const char* (*error)(void*);
  void (*release)(void*);
};

// qbemir's translator keeps global state: one context at a time takes IL, whatever engine and thread it is for. The lock also guards api().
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

// The library to dlopen when none is named: the compiled-in default, else <repo>/build/qbe-mir/libqbemir.so from ANCHOR_FILE (the
// caller's __FILE__, as build::default_driver), else the bare name for the loader's search path.
inline std::string default_lib(const char* anchor_file, const char* compiled_in = nullptr) {
  if (const char* e = std::getenv("NFCEVAL_QBEMIR_LIB")) {
    if (*e) return e;
  }
  if (compiled_in && build::file_exists(compiled_in)) return compiled_in;
  std::string f = build::repo_root_of(anchor_file);
  if (!f.empty() && build::file_exists(f + "/build/qbe-mir/libqbemir.so")) return f + "/build/qbe-mir/libqbemir.so";
  return "libqbemir.so";
}

// What Path B's code needs at run time besides the host, made global so that qbemir's dlsym finds it: libstdc++ (a C++ host has it
// already), libatomic, and Path B's support library (long double, __int128: build/qbe-mir/libnfcxxld.so next to libqbemir.so).
// Each is optional: code that needs a missing one fails to link with "undefined symbol".
inline void load_runtime(const std::string& lib) {
  ::dlopen("libstdc++.so.6", RTLD_NOW | RTLD_GLOBAL);
  ::dlopen("libatomic.so.1", RTLD_NOW | RTLD_GLOBAL);
  std::size_t s = lib.rfind('/');
  std::string ld = (s == std::string::npos ? std::string() : lib.substr(0, s + 1)) + "libnfcxxld.so";
  if (s != std::string::npos && build::file_exists(ld)) ::dlopen(ld.c_str(), RTLD_NOW | RTLD_GLOBAL);
}

// qbemir's entry points, loaded once per process (from LIB on the first call; later calls get the same ones whatever they name).
// Null with *ERR set when the library cannot be loaded. Call with the lock held.
inline const Api* api(const std::string& lib, std::string* err) {
  static Api a;
  static bool ok = false;
  if (ok) return &a;
#ifdef NFCEVAL_QBEMIR_STATIC
  (void)lib;
  a.make = reinterpret_cast<void* (*)(int)>(&qbemir_new);
  a.add_il = reinterpret_cast<int (*)(void*, const char*, const char*, std::size_t)>(&qbemir_add_il);
  a.link = reinterpret_cast<int (*)(void*, int)>(&qbemir_link);
  a.sym = reinterpret_cast<void* (*)(void*, const char*)>(&qbemir_sym);
  a.init = reinterpret_cast<void (*)(void*)>(&qbemir_init);
  a.fini = reinterpret_cast<int (*)(void*)>(&qbemir_fini);
  a.cache = reinterpret_cast<int (*)(void*, const char*)>(&qbemir_cache);
  a.cache_save = reinterpret_cast<int (*)(void*)>(&qbemir_cache_save);
  a.cache_stats = reinterpret_cast<void (*)(void*, std::size_t*, std::size_t*)>(&qbemir_cache_stats);
  a.error = reinterpret_cast<const char* (*)(void*)>(&qbemir_error);
  a.release = reinterpret_cast<void (*)(void*)>(&qbemir_free);
  load_runtime(std::string());
#else
  // RTLD_LOCAL: MIR's and QBE's symbols stay out of the global scope (the library exports only qbemir_* anyway). Never closed.
  void* h = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    const char* e = ::dlerror();
    *err = "cannot load qbemir (" + lib + "; build it with scripts/setup-qbe-mir.sh, or set NFCEVAL_QBEMIR_LIB): " + (e ? e : "?");
    return nullptr;
  }
  struct Entry {
    const char* name;
    void** slot;
    bool optional;
  } entries[] = {
      {"qbemir_new", reinterpret_cast<void**>(&a.make)},
      {"qbemir_add_il", reinterpret_cast<void**>(&a.add_il)},
      {"qbemir_link", reinterpret_cast<void**>(&a.link)},
      {"qbemir_sym", reinterpret_cast<void**>(&a.sym)},
      {"qbemir_init", reinterpret_cast<void**>(&a.init)},
      {"qbemir_fini", reinterpret_cast<void**>(&a.fini), true},
      {"qbemir_cache", reinterpret_cast<void**>(&a.cache)},
      {"qbemir_cache_save", reinterpret_cast<void**>(&a.cache_save)},
      {"qbemir_cache_stats", reinterpret_cast<void**>(&a.cache_stats)},
      {"qbemir_error", reinterpret_cast<void**>(&a.error)},
      {"qbemir_free", reinterpret_cast<void**>(&a.release)},
  };
  for (const Entry& en : entries) {
    if (!(*en.slot = ::dlsym(h, en.name)) && !en.optional) {
      *err = lib + " has no " + en.name;
      ::dlclose(h);
      return nullptr;
    }
  }
  load_runtime(lib);
#endif
  ok = true;
  return &a;
}

// One snippet's code: a qbemir context. It is freed only by release (Engine::forget, set_max_loaded): once the code has run, it may
// have registered exit handlers (its static destructors, through qbemir_init and __cxa_atexit) or left pointers to its code in the
// host (a vtable, a function pointer), so by default the code stays until the process exits, as a dlopen'd object that is never
// dlclosed.
struct Unit {
  void* ctx = nullptr;
  void* entry = nullptr;
  std::size_t from_cache = 0, compiled = 0;  // functions: taken from qbemir's code cache, compiled by MIR (so far)
};

// Compiles IL (named NAME in messages) and finds ENTRY in it, with qbemir's code cache in CODE_CACHE ("" for none). The static
// constructors have run when this returns true. Otherwise *ERR says why.
inline bool load(const Api& a, const std::string& il, const std::string& name, const std::string& code_cache, int opt,
                 const char* entry, Unit* u, std::string* err) {
  void* q = nullptr;
  void* e = nullptr;
  {
    Locked l;
    q = a.make(opt);
    if (!q) {
      *err = "qbemir: MIR could not be set up";
      return false;
    }
    if (!code_cache.empty() && a.cache(q, code_cache.c_str()) != 0) {
      *err = "qbemir: cannot use the code cache " + code_cache;
      a.release(q);
      return false;
    }
    // lazily: a function is compiled on its first call (or taken from the cache), so code the snippet never reaches costs nothing
    if (a.add_il(q, name.c_str(), il.data(), il.size()) != 0 || a.link(q, 1) != 0) {
      *err = std::string("qbemir: ") + a.error(q);
      a.release(q);  // nothing of it has run
      return false;
    }
    e = a.sym(q, entry);
    if (!e) {
      *err = "qbemir: the code has no " + std::string(entry);
      a.release(q);
      return false;
    }
  }
  a.init(q);  // outside the lock: a constructor may evaluate a snippet itself
  u->ctx = q;
  u->entry = e;
  return true;
}

// Runs the unit's destructors (qbemir_fini, outside the lock: a destructor may evaluate a snippet itself) and frees its code, as
// a dlclose would. The caller promises that nothing points into the code or its data any more. False, with *ERR saying why, when
// qbemir keeps it (its code imports atexit or a thread_local destructor, or the library has no qbemir_fini): then it stays.
inline bool release(const Api& a, Unit* u, std::string* err) {
  if (!a.fini) {
    *err = "qbemir: the library has no qbemir_fini";
    return false;
  }
  if (a.fini(u->ctx) != 0) {
    Locked l;
    *err = std::string("qbemir: ") + a.error(u->ctx);
    return false;
  }
  Locked l;
  a.release(u->ctx);
  u->ctx = nullptr;
  u->entry = nullptr;
  return true;
}

// After a call: saves what lazy compiling added to the code cache, and counts.
inline void after_call(const Api& a, Unit* u) {
  Locked l;
  a.cache_save(u->ctx);
  a.cache_stats(u->ctx, &u->from_cache, &u->compiled);
}

}  // namespace jit
}  // namespace nfceval
