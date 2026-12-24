/* ruby/thread.h: the runtime runs one thread and has no lock to release, so a call without the GVL is a direct call */
#ifndef NFCX_CRUBY_THREAD_H
#define NFCX_CRUBY_THREAD_H
#include "ruby.h"
typedef void rb_unblock_function_t(void *);
#define RUBY_UBF_IO ((rb_unblock_function_t *)-1)
#define RUBY_UBF_PROCESS ((rb_unblock_function_t *)-1)
#define RB_NOGVL_INTR_FAIL 1
#define RB_NOGVL_UBF_ASYNC_SAFE 2
/* Mutex (Thread::Mutex): the program's own, locked and unlocked by the calls of the class */
VALUE rb_mutex_new(void);
VALUE rb_mutex_lock(VALUE mutex);
VALUE rb_mutex_unlock(VALUE mutex);
static inline void *rb_thread_call_without_gvl(void *(*func)(void *), void *data1, rb_unblock_function_t *ubf, void *data2) {
  (void)ubf; (void)data2;
  return func(data1);
}
static inline void *rb_thread_call_without_gvl2(void *(*func)(void *), void *data1, rb_unblock_function_t *ubf, void *data2) {
  return rb_thread_call_without_gvl(func, data1, ubf, data2);
}
static inline void *rb_thread_call_with_gvl(void *(*func)(void *), void *data1) { return func(data1); }
static inline void *rb_nogvl(void *(*func)(void *), void *data1, rb_unblock_function_t *ubf, void *data2, int flags) {
  (void)flags;
  return rb_thread_call_without_gvl(func, data1, ubf, data2);
}
/* the runtime's threads are fibers of one native thread, so the caller always keeps it */
static inline int rb_thread_lock_native_thread(void) { return 1; }
#endif
