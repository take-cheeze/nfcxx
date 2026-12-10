// nfcast-rb's World behind a C interface (nfcast_rb_capi.h).
#include "nfcast_rb_capi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#include "nfcast_rb_world.hpp"

#ifndef NFCAST_RB_DEFAULT_MRBC
#define NFCAST_RB_DEFAULT_MRBC "mrbc_rb"
#endif
#ifndef NFCAST_RB_DEFAULT_LOWER
#define NFCAST_RB_DEFAULT_LOWER "mrbbc_lower"
#endif

namespace {

nfcast_rb::PipelineCompiler* g_compiler = nullptr;
nfcast_rb::World* g_world = nullptr;

void put(char* dst, std::size_t n, const std::string& s) {
  if (!dst || n == 0) return;
  std::snprintf(dst, n, "%s", s.c_str());
}

void fill(NfcastRbError* e, const nfcast_rb::RunError& r) {
  if (!e) return;
  put(e->kind, sizeof e->kind, r.kind.empty() ? "RuntimeError" : r.kind);
  put(e->message, sizeof e->message, r.message);
  e->syntax = r.syntax;
  e->compile = r.compile;
  e->exception = r.exception;
}

const char* setting(const char* given, const char* env, const char* fallback) {
  if (given && *given) return given;
  const char* v = std::getenv(env);
  return v && *v ? v : fallback;
}

// The runtime's collector is conservative here (MRBBC_GC_CONSERVATIVE): it scans the C stack of the run in progress, whose
// frames hold slots not yet written. Before a run, the stack below the caller is cleared, so a value an earlier run left
// there (in a frame since popped) does not keep its object alive.
__attribute__((noinline)) void scrub_stack() {
  char buf[256 * 1024];
  std::memset(buf, 0, sizeof buf);
  __asm__ __volatile__("" : : "r"(buf) : "memory");
}

}  // namespace

extern "C" int nfcast_rb_open(const char* mrbc_command, const char* lower_path, char* err, std::size_t errlen) {
  if (g_world) return 1;
  try {
    g_compiler = new nfcast_rb::PipelineCompiler(setting(mrbc_command, "NFCAST_RB_MRBC", NFCAST_RB_DEFAULT_MRBC),
                                                 setting(lower_path, "NFCAST_RB_LOWER", NFCAST_RB_DEFAULT_LOWER));
    g_world = new nfcast_rb::World(g_compiler);
    nfcast_rb::RunError e;
    if (!g_world->load_prelude(&e)) {
      put(err, errlen, "nfcast-rb: the prelude did not load: " + e.kind + ": " + e.message);
      delete g_world;
      delete g_compiler;
      g_world = nullptr;
      g_compiler = nullptr;
      return 0;
    }
    return 1;
  } catch (const std::exception& x) {
    put(err, errlen, std::string("nfcast-rb: ") + x.what());
  } catch (...) {
    put(err, errlen, "nfcast-rb: the World did not start");
  }
  return 0;
}

extern "C" int nfcast_rb_eval(const char* src, std::size_t len, const char* filename, MV* ret, NfcastRbError* err) {
  nfcast_rb::RunError e;
  scrub_stack();
  try {
    if (!g_world) {
      e.kind = "ScriptError";
      e.message = "nfcast-rb: no World (nfcast_rb_open)";
    } else if (g_world->eval(std::string(src ? src : "", len), ret, &e, filename && *filename ? filename : "(eval)")) {
      return 1;
    }
  } catch (const std::exception& x) {
    e = nfcast_rb::RunError{"ScriptError", std::string("nfcast-rb: ") + x.what(), false, true};
  } catch (...) {
    e = nfcast_rb::RunError{"ScriptError", "nfcast-rb: the eval failed", false, true};
  }
  fill(err, e);
  return 0;
}

extern "C" void nfcast_rb_send(const MV* recv, const char* name, long argc, const MV* argv, const MV* blk, MV* ret) {
  if (!g_world) mrbbc_raise("NotImplementedError", "nfcast-rb: no World (nfcast_rb_open)");
  g_world->send(*recv, name, argc, argv, blk, ret);
}

namespace {
void collect_entry(MV* ret) {
  mrbbc_set_nil(ret);
  mrbbc_gc_collect();
}
}  // namespace

extern "C" void nfcast_rb_collect(void) {
  MV r;
  MrbbcCallError e;
  std::memset(&e, 0, sizeof e);
  scrub_stack();
  mrbbc_run_status(collect_entry, &r, &e);
}
