// A State of nfcast-nix: its memory, its names, and what a plain Host does.
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <exception>

#include "nfcast_nix_impl.hpp"

namespace nfcast::nix {

constinit thread_local State *interp = nullptr;

// --- memory ---
void *moreMemory(size_t n) {
  constexpr size_t usual = (size_t)32 << 20;
  State &s = *interp;
  const size_t size = std::max(n, usual);
  void *m = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (m == MAP_FAILED) throw Error("out of memory");
  s.chunks.push_back({m, size});
  if (n > usual / 4) return m;   // a large object leaves the current chunk in use
  s.memory = (char *)m + n, s.memoryEnd = (char *)m + size;
  return m;
}
State::State(Host &h) : host(h) {
  Enter in(*this);
  names.push_back(new Str());   // noSym
#define X(id, text) intern(text);
  NFCAST_NIX_SYMBOLS(X)
#undef X
}
State::~State() {
  Enter in(*this);
  watch(false, 0);
  for (Owned *o = owned; o;) {
    Owned *b = o->before;
    o->~Owned();
    o = b;
  }
  for (auto *n : names) delete n;
  for (auto &[m, size] : chunks) munmap(m, size);
}

// --- symbols ---
Sym intern(std::string_view s) {
  auto &m = interp->symbols;
  auto it = m.find(s);
  if (it != m.end()) return it->second;
  auto *p = new Str(s);
  interp->names.push_back(p);
  return m.emplace(*p, (Sym)interp->names.size() - 1).first->second;
}
const Str &symName(Sym s) { return *interp->names[s]; }

// --- the stack ---
void onEvalStack(const std::function<void()> &f, size_t size) {
  struct Job {
    const std::function<void()> &f;
    State *s;
    std::exception_ptr thrown;
  } job{f, interp, {}};
  void *stack = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
  if (stack == MAP_FAILED) throw Error("cannot allocate the evaluator's stack");
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_t t;
  const int bad = pthread_attr_setstack(&at, stack, size) || pthread_create(&t, &at, [](void *p) -> void * {
    Job &j = *(Job *)p;
    interp = j.s;
    try {
      j.f();
    } catch (...) {
      j.thrown = std::current_exception();
    }
    return nullptr;
  }, &job);
  pthread_attr_destroy(&at);
  if (!bad) pthread_join(t, nullptr);
  munmap(stack, size);
  if (bad) throw Error("cannot start the evaluator");
  if (job.thrown) std::rethrow_exception(job.thrown);
}

// --- a plain host ---
void Host::log(const Str &line) { fprintf(stderr, "%s\n", line.c_str()); }
bool Host::on(const char *) { return false; }
Str Host::text(const char *) { return ""; }
bool Host::mayRead(const Str &) { return true; }
void Host::checkAccess(const Str &path) {
  if (!mayRead(path)) throw EvalError("access to path '" + path + "' is forbidden");
}
const Str *Host::virtualFile(const Str &) { return nullptr; }
Str Host::copyPath(const Str &path) { throw EvalError("there is no store that '" + path + "' could be copied to"); }
Str Host::realise(const StrSet &, Str s) { return s; }
void Host::fileContext(const Str &, const Str &, StrSet &) {}
void Host::stopped(EvalError *, const Str &) {}

}  // namespace nfcast::nix
