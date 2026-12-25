// A State of nfcast-nix: its memory, its names, and what a plain Host does.
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <typeinfo>

#include "nfcast_nix_impl.hpp"

namespace nfcast::nix {

constinit thread_local State *interp = nullptr;

// --- memory ---
void *moreMemory(size_t n, MemKind k) {
  State &s = *interp;
  if (s.heap && !s.permanent) return heapAlloc(*s.heap, n, k);
  const size_t usual = (size_t)(s.heap ? 1 : 32) << 20;   // with a collector it is for code only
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
  for (Root *r = roots; r; r = r->next) r->s = nullptr;
  endHeap();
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
void stackOverflow(Pos p) { throw EvalError("stack overflow (possible infinite recursion)", p); }
static std::pair<char *, char *> ownStack() {
  char *lo = nullptr;
  size_t n = 0;
#ifdef __APPLE__
  n = pthread_get_stacksize_np(pthread_self());
  lo = (char *)pthread_get_stackaddr_np(pthread_self()) - n;
#else
  pthread_attr_t at;
  if (pthread_getattr_np(pthread_self(), &at)) return {};
  void *p = nullptr;
  if (!pthread_attr_getstack(&at, &p, &n)) lo = (char *)p;
  pthread_attr_destroy(&at);
#endif
  return {lo, lo + n};
}
const std::pair<char *, char *> &threadStack() {
  static thread_local const std::pair<char *, char *> own = ownStack();   // for the first thread this reads /proc
  return own;
}
StackLimit::StackLimit(size_t spare) {
  const auto &own = threadStack();
  char *here = (char *)__builtin_frame_address(0);
  s->stackEnd = here >= own.first && here < own.second ? own.first + std::min(spare, (size_t)(own.second - own.first) / 2) : nullptr;
}
struct StackJob {
  const std::function<void()> &f;
  State *s;
  char *stack;
  size_t size;
  const StackPart *up;
  std::exception_ptr thrown;
  bool keep;   // the stack: what was thrown is on it
};
#ifdef __EDG__
// nfcxx keeps an exception in the memory of the thread that threw it, which is on its stack: a copy outlives that
template <class E> static bool copied(StackJob &j) {
  try {
    throw;
  } catch (E &e) {
    if (typeid(e) != typeid(E)) return false;
    j.thrown = std::make_exception_ptr(e);
    return true;
  } catch (...) {
    return false;
  }
}
static void keepThrown(StackJob &j) {
  if (copied<EvalError>(j) || copied<CatchableError>(j) || copied<Error>(j)) return;
  j.thrown = std::current_exception(), j.keep = true;
}
#else
static void keepThrown(StackJob &j) { j.thrown = std::current_exception(); }
#endif
static void *runJob(void *p) {
  StackJob &j = *(StackJob *)p;
  interp = j.s;
  char *was = j.s ? j.s->stackEnd : nullptr;
  if (j.s) j.s->stackEnd = j.stack + ((size_t)1 << 20);
  useStack(j.up, j.stack, j.stack + j.size);
  try {
    j.f();
  } catch (...) {
    keepThrown(j);
  }
  if (j.s) j.s->stackEnd = was;
  return nullptr;
}
void onEvalStack(const std::function<void()> &f, size_t size) {
  size = std::max(size, (size_t)4 << 20);
  void *stack = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
  if (stack == MAP_FAILED) throw Error("cannot allocate the evaluator's stack");
  StackJob job{f, interp, (char *)stack, size, nullptr, {}, false};
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_t t;
  bool bad = pthread_attr_setstack(&at, stack, size);
  if (!bad) withStack([&](const StackPart *here) {
    job.up = here;
    bad = pthread_create(&t, &at, runJob, &job);
    if (!bad) pthread_join(t, nullptr);
  });
  pthread_attr_destroy(&at);
  if (!job.keep) munmap(stack, size);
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
void Host::marked() {}

}  // namespace nfcast::nix
