/* The cycle collection (run.sh builds the runtime with MRBBC_RC=1 MRBBC_RC_DEFERRED=1 MRBBC_RC_COLLECT=1): garbage that
 * counts cannot free, cycles and saturated counts, is gone after a full collection, and the drains keep what is live. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "cycle_free_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "cycle_free_test has no program blocks");
}

static long base;

static void check_live(const char *what) {
  long n;
  mrbbc_gc_collect();
  n = mrbbc_gc_count();
  if (n != base) {
    fprintf(stderr, "cycle_free_test: %s left %ld objects live, not %ld\n", what, n, base);
    exit(1);
  }
}

static void body(MV *ret) {
  MV fr[4];
  MrbbcGCFrame f;
  long i;
  (void)ret;
  for (i = 0; i < 4; i++) fr[i].w = MRBBC_W_NIL;
  mrbbc_gc_enter(&f, fr, 4);
  mrbbc_ary_new(&fr[3], 1);  /* lives to the end: the live side the dead cycles point into */
  mrbbc_str_new(&fr[0], "kept", 4);
  mrbbc_ary_push(&fr[3], &fr[0]);
  mrbbc_set_nil(&fr[0]);
  mrbbc_gc_collect();
  base = mrbbc_gc_count();
  /* two Arrays that hold each other, and a Hash that holds itself and the live Array */
  for (i = 0; i < 20000; i++) {
    mrbbc_ary_new(&fr[0], 2);
    mrbbc_ary_new(&fr[1], 2);
    mrbbc_ary_push(&fr[0], &fr[1]);
    mrbbc_ary_push(&fr[1], &fr[0]);
    mrbbc_ary_push(&fr[1], &fr[3]);
    mrbbc_hash_new(&fr[2], 0);
    mrbbc_hash_set(&fr[2], &fr[2], &fr[3]);
  }
  for (i = 0; i < 3; i++) mrbbc_set_nil(&fr[i]);
  check_live("the cycles");
  /* more holders than a count holds: the count sticks, and only the trace frees the String */
  mrbbc_ary_new(&fr[0], 1);
  mrbbc_str_new(&fr[1], "shared", 6);
  for (i = 0; i < 1000; i++) mrbbc_ary_push(&fr[0], &fr[1]);
  for (i = 0; i < 2; i++) mrbbc_set_nil(&fr[i]);
  check_live("the saturated count");
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "cycle_free_test";
  mrbbc_run(body, &ret);
  printf("cycle_free_test: ok (%ld objects live)\n", base);
  return 0;
}
