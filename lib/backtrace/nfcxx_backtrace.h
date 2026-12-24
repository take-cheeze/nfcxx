/* Fast call stack capture (docs/notes/fast-backtrace.md), after Branimir Karadzic's "Fast call stack backtrace"
 * (https://bkaradzic.github.io/posts/fast-call-stack-backtrace/). Header only, C and C++.
 *
 *   uint32_t n = nfcxx_backtrace_fast(0, 32, pcs);    the frame pointer chain: a few loads per frame
 *   uint32_t n = nfcxx_backtrace_exact(0, 32, pcs);   the unwinder (_Unwind_Backtrace): slow, needs no frame pointers
 *
 * Both write return addresses, innermost first: pcs[0] is in the function that made the call. They leave out the first
 * `skip`, write at most `max` and return the number written.
 *
 * The fast walk sees the frames of code that keeps a frame pointer: everything nfcxx compiles through Path B (QBE sets one up
 * in every function that makes a call), and other code built with -fno-omit-frame-pointer, the gcc backend's included. At a frame of code
 * without one (the C library, libstdc++) the chain ends or skips callers. It never reads outside the thread's stack, so a
 * register that such code used for something else cannot make it fault. On another stack (a coroutine's) it returns 0.
 */
#ifndef NFCXX_BACKTRACE_H
#define NFCXX_BACKTRACE_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <unwind.h>

#ifdef __cplusplus
extern "C" {
#endif

/* x86-64, i386 and AArch64 keep {caller's frame pointer, return address} at the frame pointer. Elsewhere the fast walk
 * returns 0. */
#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__)
#define NFCXX_BACKTRACE_HAS_FAST 1
#else
#define NFCXX_BACKTRACE_HAS_FAST 0
#endif

/* (declared here because C sees the first only with _GNU_SOURCE, and the second not with -std=c99) */
#if defined(__GLIBC__)
extern int pthread_attr_getstack(const pthread_attr_t *__restrict, void **__restrict, size_t *__restrict) __THROW;
extern int pthread_getattr_np(pthread_t, pthread_attr_t *) __THROW;
#elif defined(__linux__)
extern int pthread_getattr_np(pthread_t, pthread_attr_t *);
#endif

struct nfcxx_backtrace_stack_ {
  uintptr_t begin, end; /* lowest address, one past the highest; end is 0 when they are not known */
};

/* The calling thread's stack. */
static inline struct nfcxx_backtrace_stack_ nfcxx_backtrace_thread_stack_(void) {
  struct nfcxx_backtrace_stack_ s = {0, 0};
#if defined(__APPLE__)
  s.end = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
  s.begin = s.end - pthread_get_stacksize_np(pthread_self());
#elif defined(__linux__)
  pthread_attr_t attr;
  void *lo = NULL;
  size_t size = 0;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) return s;
  if (pthread_attr_getstack(&attr, &lo, &size) == 0 && size != 0) {
    s.begin = (uintptr_t)lo;
    s.end = s.begin + size;
  }
  pthread_attr_destroy(&attr);
#endif
  return s;
}

/* The walk itself: from frame pointer `fp`, reading only below `end`. No calls, no allocation, no thread-local state: it is
 * the one to use on a stack that is not the thread's own (a coroutine's, a signal stack), whose end the caller knows. */
static inline uint32_t nfcxx_backtrace_walk(const void *fp, uintptr_t end, uint32_t skip, uint32_t max, uintptr_t *out) {
  uint32_t num = 0;
#if NFCXX_BACKTRACE_HAS_FAST
  const uintptr_t record = 2 * sizeof(uintptr_t);
  uintptr_t cur = (uintptr_t)fp;
  if (end < record) return 0;
  while (num < max && cur % sizeof(uintptr_t) == 0 && cur <= end - record) {
    const uintptr_t *frame = (const uintptr_t *)cur;
    uintptr_t next = frame[0], pc = frame[1];
    if (pc == 0) break;
    if (skip > 0)
      skip--;
    else
      out[num++] = pc;
    if (next <= cur) break; /* a caller's frame is higher up; 0 ends the chain */
    cur = next;
  }
#else
  (void)fp, (void)end, (void)skip, (void)max, (void)out;
#endif
  return num;
}

/* The first call in a thread asks the C library for the stack's bounds (on Linux's main thread that reads /proc/self/maps and
 * allocates); the later ones only walk. Make that first call early if the captures run in an allocator or a signal handler. */
__attribute__((noinline, unused)) static uint32_t nfcxx_backtrace_fast(uint32_t skip, uint32_t max, uintptr_t *out) {
  static __thread struct nfcxx_backtrace_stack_ stack;
  uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
  if (stack.end == 0) stack = nfcxx_backtrace_thread_stack_();
  if (fp < stack.begin) return 0; /* another stack, below the thread's: the memory between them need not be mapped */
  return nfcxx_backtrace_walk((const void *)fp, stack.end, skip, max, out);
}

struct nfcxx_backtrace_state_ {
  uint32_t skip, max, num;
  uintptr_t *out;
};

__attribute__((unused)) static _Unwind_Reason_Code nfcxx_backtrace_step_(struct _Unwind_Context *ctx, void *arg) {
  struct nfcxx_backtrace_state_ *s = (struct nfcxx_backtrace_state_ *)arg;
  uintptr_t pc = (uintptr_t)_Unwind_GetIP(ctx);
  if (s->num >= s->max || pc == 0) return _URC_END_OF_STACK;
  if (s->skip > 0)
    s->skip--;
  else
    s->out[s->num++] = pc;
  return _URC_NO_REASON;
}

__attribute__((noinline, unused)) static uint32_t nfcxx_backtrace_exact(uint32_t skip, uint32_t max, uintptr_t *out) {
  struct nfcxx_backtrace_state_ s;
  s.skip = skip;
  s.max = max;
  s.num = 0;
  s.out = out;
  /* the unwinder reports this function first */
  if (s.skip != UINT32_MAX) s.skip++;
  _Unwind_Backtrace(nfcxx_backtrace_step_, &s);
  return s.num;
}

#ifdef __cplusplus
}
#endif

#endif
