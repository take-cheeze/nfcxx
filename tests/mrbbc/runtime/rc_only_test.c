/* Freeing by count alone (run.sh builds the runtime with MRBBC_RC=1, no tracing collector): garbage made in loops is
 * freed by its counts, and a long chain of Arrays dropped at once is freed without recursion. With counted frames each
 * runtime call that writes a frame slot is followed by mrbbc_rc_after_call, as the lowered code of --rc-counts does, so
 * the slot's old value is released; under MRBBC_RC_DEFERRED the slots hold no counts and the drain pins them. The live
 * object count must stay small. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_only_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_only_test has no program blocks");
}

static long worst;

static void check_live(const char *what, long limit) {
  long n;
  mrbbc_gc_collect();
  n = mrbbc_gc_count();
  if (n > worst) worst = n;
  if (n > limit) {
    fprintf(stderr, "rc_only_test: %s left %ld objects live (limit %ld)\n", what, n, limit);
    exit(1);
  }
}

#if defined(MRBBC_RC_DEFERRED) && MRBBC_RC_DEFERRED
#define AFTER(slot, call) \
  do {                    \
    call;                 \
  } while (0)
#define COPY_COUNT(w) ((void)(w))
#else
#define AFTER(slot, call)              \
  do {                                 \
    MRBBC_WORD old_ = (slot).w;        \
    call;                              \
    mrbbc_rc_after_call(&(slot), old_); \
  } while (0)
#define COPY_COUNT(w) mrbbc_rc_inc_word(w)
#endif

static void item_str(MV *dst, long i, const char *pre) {
  char buf[64];
  int n = snprintf(buf, sizeof buf, "%s%ld", pre, i);
  AFTER(*dst, mrbbc_str_new(dst, buf, n));
}

static void body(MV *ret) {
  MV fr[4];
  MrbbcGCFrame f;
  long i, base;
  (void)ret;
  for (i = 0; i < 4; i++) fr[i].w = MRBBC_W_NIL;
  mrbbc_gc_enter(&f, fr, 4);
  mrbbc_gc_collect();
  base = mrbbc_gc_count();
  /* strings and small Arrays, each round's replacing the last */
  for (i = 0; i < 100000; i++) {
    item_str(&fr[0], i, "s");
    AFTER(fr[1], mrbbc_ary_new(&fr[1], 2));
    mrbbc_ary_push(&fr[1], &fr[0]);
    mrbbc_ary_push(&fr[1], &fr[0]);
  }
  check_live("the loop of strings", base + 64);
  /* a Hash whose values are overwritten, and an object whose instance variable is */
  AFTER(fr[2], mrbbc_hash_new(&fr[2], 0));
  for (i = 0; i < 20000; i++) {
    item_str(&fr[0], i % 50, "k");
    item_str(&fr[1], i, "v");
    mrbbc_hash_set(&fr[2], &fr[0], &fr[1]);
  }
  check_live("the Hash", base + 200);
  AFTER(fr[2], mrbbc_set_nil(&fr[2]));
  check_live("the dropped Hash", base + 64);
  /* a chain of 200000 Arrays, each holding the last: dropping the head frees them all, one at a time */
  for (i = 0; i < 200000; i++) {
    AFTER(fr[1], mrbbc_ary_new(&fr[1], 1));
    mrbbc_ary_push(&fr[1], &fr[2]);
    AFTER(fr[2], fr[2] = fr[1]; COPY_COUNT(fr[1].w));
  }
  AFTER(fr[1], mrbbc_set_nil(&fr[1]));
  AFTER(fr[2], mrbbc_set_nil(&fr[2]));
  check_live("the dropped chain", base + 64);
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "rc_only_test";
  mrbbc_run(body, &ret);
  printf("rc_only_test: ok (at most %ld objects live)\n", worst);
  return 0;
}
