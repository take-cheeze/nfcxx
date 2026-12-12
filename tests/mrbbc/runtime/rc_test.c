/* The reference-count verifier's test (run.sh builds the runtime with MRBBC_RC_VERIFY=1): Hash values and keys, object
 * instance variables and closures' values (C blocks, data), are overwritten and stored many times, with the collector run between the rounds. Each collection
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

/* a C block whose data is the value it was made with (not called here) */
static void noop_block(MV *ret, const MV *blk, MV *argv, long argc, const MV *passed) {
  (void)ret; (void)blk; (void)argv; (void)argc; (void)passed;
}

/* closures made of C functions, each holding a string as its data, kept in an Array that is replaced round by round */
static void clo_part(MV *fr) {
#define ary fr[0]
#define data fr[1]
#define blk fr[2]
#define t fr[3]
  long i, round;
  mrbbc_ary_new(&ary, 0);
  for (round = 0; round < 4; round++) {
    mrbbc_ary_new(&ary, 0);
    for (i = 0; i < 200; i++) {
      item_str(&data, i + round, "data");
      mrbbc_cblock(&blk, noop_block, &data, 0);
      mrbbc_ary_push(&ary, &blk);
      item_str(&t, i, "junk");
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef ary
#undef data
#undef blk
#undef t
}

/* constants and global variables holding strings, overwritten round by round (the class of Object and the global list hold them) */
static void const_part(MV *fr) {
#define v fr[0]
#define t fr[1]
  long i, round;
  for (round = 0; round < 4; round++) {
    for (i = 0; i < 100; i++) {
      item_str(&v, i + round, "const");
      mrbbc_setconst_object("RC_CONST", &v);
      mrbbc_setglobal("$rc_global", &v);
      item_str(&t, i, "junk");
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef v
#undef t
}

/* define_method bodies (C blocks holding a string each) replaced round by round, so each replacement drops the old body's count */
static void dm_part(MV *fr) {
#define cls fr[0]
#define data fr[1]
#define blk fr[2]
#define name fr[3]
#define out fr[4]
  long i, round;
  mrbbc_object_class(&cls);
  mrbbc_sym(&name, "rc_dm");
  for (round = 0; round < 4; round++) {
    for (i = 0; i < 50; i++) {
      item_str(&data, i + round, "dm");
      mrbbc_cblock(&blk, noop_block, &data, 0);
      mrbbc_define_method(&out, &cls, &name, &blk, 1, -1, 0, 0, NULL, NULL);
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef cls
#undef data
#undef blk
#undef name
#undef out
}

/* closures owning heap frames (mrbbc_frame_alloc, kept by mrbbc_clo_own): each round's frames are reachable only through
 * the closures that own them, so a frame whose owner count is short is freed while a closure still refers to it */
static void frame_part(MV *fr) {
#define ary fr[0]
#define data fr[1]
#define blk fr[2]
#define t fr[3]
  long i, round;
  void *frame, *disp[1];
  mrbbc_ary_new(&ary, 0);
  for (round = 0; round < 4; round++) {
    mrbbc_ary_new(&ary, 0);
    for (i = 0; i < 100; i++) {
      item_str(&data, i + round, "frame");
      mrbbc_cblock(&blk, noop_block, &data, 0);
      frame = mrbbc_frame_alloc(3);
      disp[0] = frame;
      mrbbc_clo_own(&blk, frame, frame, disp, 1);
      mrbbc_ary_push(&ary, &blk);
      item_str(&t, i, "junk");
    }
    mrbbc_gc_set_threshold(1);
    mrbbc_gc_collect();
    mrbbc_gc_set_threshold(0);
  }
#undef ary
#undef data
#undef blk
#undef t
}

static void body(MV *ret) {
  MV fr[5];
  MrbbcGCFrame f;
  (void)ret;
  mrbbc_gc_enter(&f, fr, 5);
  hash_part(fr);
  obj_part(fr);
  clo_part(fr);
  const_part(fr);
  dm_part(fr);
  frame_part(fr);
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
