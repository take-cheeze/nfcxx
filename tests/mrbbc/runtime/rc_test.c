/* The reference-count verifier's test (run.sh builds the runtime with MRBBC_RC_VERIFY=1): Hash values and keys, and object
 * instance variables, are overwritten and stored many times, with the collector run between the rounds. Each collection
 * checks the counts against the heap edges it marks (rc_verify in mrbrt.c), so a store that does not count aborts the test. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_test has no program blocks");
}

/* dst = a new string "<pre><i>" */
static void item_str(MV *dst, long i, const char *pre) {
  char buf[64];
  int n = snprintf(buf, sizeof buf, "%s%ld", pre, i);
  mrbbc_str_new(dst, buf, n);
}

static void hash_part(MV *fr) {
#define h fr[0]
#define k fr[1]
#define v fr[2]
#define t fr[3]
  long i, round;
  mrbbc_hash_new(&h, 0);
  for (round = 0; round < 6; round++) {
    for (i = 0; i < 400; i++) {
      item_str(&k, i, "key");
      item_str(&v, i + round, "val");
      mrbbc_hash_set(&h, &k, &v);  /* an insert, or an overwrite of the value */
      item_str(&t, i, "junk");
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef h
#undef k
#undef v
#undef t
}

static void obj_part(MV *fr) {
#define o fr[0]
#define cls fr[1]
#define v fr[2]
#define t fr[3]
  long i, round;
  mrbbc_object_class(&cls);
  for (round = 0; round < 5; round++) {
    mrbbc_alloc(&o, &cls);
    for (i = 0; i < 40; i++) {
      item_str(&v, i + round, "val");
      mrbbc_setiv(&o, "@a", &v);  /* an overwrite of the instance variable */
      item_str(&t, i, "junk");
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef o
#undef cls
#undef v
#undef t
}

static void body(MV *ret) {
  MV fr[4];
  MrbbcGCFrame f;
  (void)ret;
  mrbbc_gc_enter(&f, fr, 4);
  hash_part(fr);
  obj_part(fr);
  mrbbc_gc_collect();
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "rc_test";
  mrbbc_run(body, &ret);
  puts("rc_test: ok");
  return 0;
}
