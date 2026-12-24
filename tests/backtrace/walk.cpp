// The fast walk against the unwinder: the same return addresses for every frame of the program, through recursion, a virtual
// call, a lambda, a template and frames with alloca-like and callee-saved state; skip and max; threads; no fault when the
// chain goes through C library code.
#include "../../lib/backtrace/nfcxx_backtrace.h"
#include <cstdio>
#include <cstdlib>
#include <pthread.h>
#include <ucontext.h>

#define NOINLINE __attribute__((noinline))
enum { MAX = 64 };
static uintptr_t fast[MAX], exact[MAX];
static uint32_t nfast, nexact;
static volatile int sink;
static int failures;

static void check(bool ok, const char *what) {
  if (!ok) { std::printf("FAIL %s\n", what); failures++; }
}

// Both captures are made in this one function: entry 0 differs (two call sites), the callers' entries must not.
NOINLINE static void capture() {
  nfast = nfcxx_backtrace_fast(0, MAX, fast);
  nexact = nfcxx_backtrace_exact(0, MAX, exact);
  sink = sink + 1;
}

// `frames` entries after the first are the program's
static void compare(uint32_t frames, const char *what) {
  bool ok = nfast >= frames + 1 && nexact >= frames + 1;
  for (uint32_t i = 1; ok && i <= frames; i++) ok = fast[i] == exact[i];
  check(ok, what);
  if (!ok) {
    std::printf("  fast %u, exact %u, want %u\n", nfast, nexact, frames + 1);
    for (uint32_t i = 0; i < frames + 1; i++)
      std::printf("  %u: %#lx %#lx\n", i, i < nfast ? (long)fast[i] : 0, i < nexact ? (long)exact[i] : 0);
  }
}

NOINLINE static int recurse(int n) {
  if (n == 0) { capture(); return 1; }
  int r = recurse(n - 1);
  sink = sink + r;
  return r + 1;
}

struct Base { virtual int go(int) = 0; virtual ~Base() {} };
struct Derived : Base {
  NOINLINE int go(int n) override { int r = recurse(n); sink = sink + r; return r; }
};
template <class F> NOINLINE static int apply(F f, int n) { int r = f(n); sink = sink + r; return r; }
static Base *volatile object;

NOINLINE static int skip_max() {
  uintptr_t all[MAX], part[MAX];
  uint32_t n[4];
  for (int i = 0; i < 4; i++) {   // (entry 0 is not compared: an unrolled loop has a call site for each turn)
    n[i] = nfcxx_backtrace_fast(i == 1 ? 1 : i == 3 ? 1000 : 0, i == 2 ? 2 : MAX - 1, i == 0 ? all : part);
    if (i == 0) check(n[0] >= 3, "depth");
    if (i == 1) check(n[1] == n[0] - 1 && part[0] == all[1] && part[1] == all[2], "skip");
    if (i == 2) check(n[2] == 2 && part[1] == all[1], "max");
  }
  check(n[3] == 0, "skip past the end");
  part[0] = 42;
  check(nfcxx_backtrace_fast(0, 0, part) == 0 && part[0] == 42, "max 0");
  check(nfcxx_backtrace_exact(0, 1, part) == 1 && part[0] != 42, "exact max 1");
  return failures;
}
NOINLINE static int skip_max_caller() { int r = skip_max(); sink = sink + r; return r; }

static int by_value(const void *a, const void *b) {
  capture();
  return *(const int *)a - *(const int *)b;
}

static void *thread(void *) {
  recurse(5);
  compare(6, "thread");
  return nullptr;
}

// Frame records made by hand: the walk must stop at each kind of bad link and read nothing at or past the end.
static void bad_links() {
  uintptr_t s[8], out[8];
  uintptr_t end = (uintptr_t)(s + 8);
  auto link = [&](uintptr_t next) { s[0] = next; s[1] = 11; s[2] = 0; s[3] = 22; s[7] = 33; };
  link((uintptr_t)(s + 2));
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 2 && out[0] == 11 && out[1] == 22, "good link");
  link((uintptr_t)s);
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 1, "link to itself");
  link((uintptr_t)(s + 2) + 1);
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 1, "misaligned link");
  link((uintptr_t)(s + 7));
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 1, "record across the end");
  link(~(uintptr_t)7);
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 1, "link past the end");
  link((uintptr_t)(s + 2));
  s[3] = 0;
  check(nfcxx_backtrace_walk(s, end, 0, 8, out) == 1, "no return address");
  check(nfcxx_backtrace_walk(s, 0, 0, 8, out) == 0, "unknown end");
}

// On a stack that is not the thread's own the fast walk gives nothing, and the walk with that stack's end works.
static ucontext_t back, co;
alignas(16) static char costack[256 * 1024];
static uint32_t nco, nwalk;
static void coroutine() {
  uintptr_t out[MAX];
  nco = nfcxx_backtrace_fast(0, MAX, out);
  nwalk = nfcxx_backtrace_walk(__builtin_frame_address(0), (uintptr_t)(costack + sizeof costack), 0, MAX, out);
}
static void other_stack() {
  getcontext(&co);
  co.uc_stack.ss_sp = costack;
  co.uc_stack.ss_size = sizeof costack;
  co.uc_link = &back;
  makecontext(&co, coroutine, 0);
  swapcontext(&back, &co);
  check(nco == 0, "another stack");
  check(nwalk >= 1, "another stack, its end given");
}

int main() {
  recurse(0);
  compare(2, "one call");
  recurse(20);
  compare(22, "recursion");
  Derived d;
  object = &d;
  object->go(3);
  compare(6, "virtual call");
  apply([](int n) { int r = object->go(n); sink = sink + r; return r; }, 2);
  compare(5, "lambda and template");
  skip_max_caller();
  bad_links();
  other_stack();
  pthread_t t;
  pthread_create(&t, nullptr, thread, nullptr);
  pthread_join(t, nullptr);
  int v[100];
  for (int i = 0; i < 100; i++) v[i] = (i * 37) % 100;
  std::qsort(v, 100, sizeof v[0], by_value);
  check(v[0] == 0 && v[99] == 99 && nfast >= 1, "through qsort");
  if (failures == 0) std::puts("ok");
  return failures != 0;
}
