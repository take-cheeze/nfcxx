/* The collector's test (tests/mrbbc/runtime/run.sh): objects that die in a loop are swept and the count drops after a
 * collection; with the threshold at 1 the count stays small; and the live objects survive (an array's elements, a hash's
 * values, an instance's instance variables). It runs under mrbbc_run, as the program does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mrbrt.h"

static int failures = 0;

static void check(int ok, const char *what, long got) {
  if (!ok) {
    fprintf(stderr, "gc_test: FAILED: %s (got %ld)\n", what, got);
    failures++;
  }
}

/* dst = a new string "item<i>" */
static void item_str(MV *dst, long i) {
  char buf[32];
  int n = snprintf(buf, sizeof buf, "item%ld", i);
  mrbbc_str_new(dst, buf, n);
}

/* The lowered module defines the program's methods. This test has none, so a call of one is an error. */
void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id;
  (void)ret;
  (void)argv;
  (void)blk;
  (void)argc;
  mrbbc_raise("NotImplementedError", "gc_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret;
  (void)blk;
  (void)argv;
  (void)argc;
  mrbbc_raise("NotImplementedError", "gc_test has no program blocks");
}

/* The test's values are the registers of a frame of its own, registered with the collector as a lowered function's are
 * (precise roots, mrbrt.h; the conservative scan finds them too). */
#define s fr[0]
#define a fr[1]
#define t fr[2]
#define h fr[3]
#define k fr[4]
#define v fr[5]
#define got fr[6]
#define eq fr[7]
#define cls fr[8]
#define o fr[9]

/* More symbols than the first table holds, from names that stay put: each keeps its name and is found again. */
static char names[5000][8];
static void many_symbols(void) {
  MV sym;
  long i, bad = 0;
  long first[5000];
  for (i = 0; i < 5000; i++) {
    snprintf(names[i], sizeof names[i], "s%ld", i);
    mrbbc_sym(&sym, names[i]);
    first[i] = mrbbc_sym_index(&sym);
  }
  for (i = 0; i < 5000; i++) {
    char again[8];
    snprintf(again, sizeof again, "s%ld", i);
    mrbbc_sym(&sym, names[i]);
    bad += mrbbc_sym_index(&sym) != first[i] || strcmp(mrbbc_sym_name(first[i]), again) != 0;
  }
  check(bad == 0, "5000 symbols keep their ids and names", bad);
}

/* A heap frame that a block value owns (mrbbc_clo_own) outlives the collections, with the values it holds; the block keeps
 * the frame and its home (the same frame here) and a second block made with no owner keeps nothing of its own. */
static void owned_frames(void) {
  MV fr[3], self;
  MrbbcGCFrame gf;
  void *fo;
  MV *f;
  long i;
  mrbbc_gc_enter(&gf, fr, 3);
  mrbbc_set_nil(&self);
  /* the block is made first and rooted in fr[0]: the frame is owned as soon as it exists, before anything else allocates
   * (a collection in between would sweep the frame, which nothing else refers to) */
  mrbbc_block(&fr[0], NULL, 0, &self, NULL, NULL);
  fo = mrbbc_frame_alloc(2);
  mrbbc_clo_own(&fr[0], fo, NULL, NULL, 0); /* the frame only: no home owner masks a missing mark */
  f = fo;
  item_str(&f[0], 41);
  fo = NULL;
  for (i = 0; i < 300; i++) {
    void *g = mrbbc_frame_alloc(1);
    /* garbage: frames nothing owns. An Integer, not a String: a String allocates, and a collection in it would free g, which
     * is a C local and not a root (the runtime's rule for values held across an allocation) */
    mrbbc_int_new((MV *)g, i);
  }
  mrbbc_gc_collect();
  /* a freed frame's memory is reused by frames of the same size (so a frame the collector wrongly freed reads as garbage) */
  for (i = 0; i < 20000; i++) {
    void *g = mrbbc_frame_alloc(2);
    mrbbc_int_new(&((MV *)g)[0], i + 1000); /* an Integer, as above: no allocation while g is unrooted */
  }
  item_str(&fr[1], 41);
  mrbbc_binop(MRBBC_OP_EQ, &fr[2], &f[0], &fr[1]);
  check(mrbbc_tag(&fr[2]) == MRBBC_TRUE, "the owned frame kept its value", 0);
  mrbbc_gc_leave(&gf);
}

static void body(MV *ret) {
  MV fr[10];
  MrbbcGCFrame gf;
  long i, before, after, peak = 0;

  (void)ret;
  mrbbc_gc_enter(&gf, fr, 10);
  /* 1. The garbage of a loop is counted until a collection, and the collection sweeps it. The last string and array stay
   * reachable from the locals. */
  mrbbc_gc_set_threshold(1L << 30);
  for (i = 0; i < 1000; i++) {
    item_str(&s, i);
    mrbbc_ary_new(&a, 2);
    mrbbc_ary_push(&a, &s);
  }
  before = mrbbc_gc_count();
  mrbbc_gc_collect();
  after = mrbbc_gc_count();
  check(before >= 2000, "the loop's objects are counted before a collection", before);
  check(after <= 10, "a collection sweeps the loop's garbage", after);

  /* 2. With the threshold forced to 1, every allocation collects first, so the count stays small through the loop. */
  mrbbc_gc_set_threshold(1);
  for (i = 0; i < 1000; i++) {
    item_str(&s, i);
    mrbbc_ary_new(&a, 2);
    mrbbc_ary_push(&a, &s);
    if (mrbbc_gc_count() > peak) peak = mrbbc_gc_count();
  }
  check(peak <= 10, "with the threshold at 1 the count stays small", peak);

  /* 3. Live objects survive collections that run while they are reachable only from other live objects: an array of 200
   * strings, a hash with a symbol key, and an instance with an instance variable. */
  mrbbc_ary_new(&a, 0);
  for (i = 0; i < 200; i++) {
    item_str(&t, i);
    mrbbc_ary_push(&a, &t);
  }
  mrbbc_hash_new(&h, 0);
  mrbbc_sym(&k, "name");
  item_str(&v, 999);
  mrbbc_hash_set(&h, &k, &v);
  mrbbc_object_class(&cls);
  mrbbc_alloc(&o, &cls);
  item_str(&v, 7);
  mrbbc_setiv(&o, "@v", &v);
  for (i = 0; i < 300; i++) item_str(&t, i); /* garbage, so collections run while the containers are live */
  mrbbc_gc_collect();

  check(mrbbc_ary_len(&a) == 200, "the array kept its 200 elements", mrbbc_ary_len(&a));
  for (i = 0; i < 200; i++) {
    mrbbc_ary_elt(&got, &a, i);
    item_str(&t, i);
    mrbbc_binop(MRBBC_OP_EQ, &eq, &got, &t);
    check(mrbbc_tag(&eq) == MRBBC_TRUE, "an element of the array survived", i);
  }
  mrbbc_karg(&got, &h, "name");
  item_str(&t, 999);
  mrbbc_binop(MRBBC_OP_EQ, &eq, &got, &t);
  check(mrbbc_tag(&eq) == MRBBC_TRUE, "the hash value survived", 0);
  check(mrbbc_kw_flag(&h) == 2, "the hash lost its key", 0);
  mrbbc_getiv(&got, &o, "@v");
  item_str(&t, 7);
  mrbbc_binop(MRBBC_OP_EQ, &eq, &got, &t);
  check(mrbbc_tag(&eq) == MRBBC_TRUE, "the instance variable survived", 0);

  owned_frames();
  many_symbols();
  {
    static char registered[] = "manual", queried[] = "manual";
    mrbbc_def_in(&cls, registered, 7, 0, -1, 0);
    mrbbc_gc_collect();
    check(mrbbc_find(&o, queried, 3, 0) == 7, "lookup by equal method name", 0);
    mrbbc_def_in(&cls, queried, 8, 93, 93, 0);
    check(mrbbc_find(&o, registered, 93, 0) == 8, "redefined method with maximum positional arity", 0);
  }
  {
    static char keys[70][8];
    for (int i = 0; i < 70; ++i) {
      snprintf(keys[i], sizeof keys[i], "Key%d", i);
      mrbbc_int_new(&v, i);
      mrbbc_setconst_object(keys[i], &v);
    }
    mrbbc_int_new(&v, 100);
    mrbbc_setconst_object("Key32", &v);
    mrbbc_gc_collect();
    for (int i = 0; i < 70; ++i) {
      static char lookup[70][8];
      char *key = lookup[i];
      int64_t value;
      snprintf(key, sizeof lookup[i], "Key%d", i);
      mrbbc_getconst(&got, key);
      check(mrbbc_int_read(&got, &value) && value == (i == 32 ? 100 : i), "constant across pages", i);
    }
  }
  /* The second slice shares a run, but a skipped definition must break it; a run holds two visibilities, so a second one
   * continues it and a third starts another run. */
  {
    static const char *const methods[] = {"slice_a", "slice_b", "skipped", "slice_c", "slice_d", "slice_e"};
    static const unsigned char info[] = {1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0, 6, 0, 0, 0};
    mrbbc_gc_set_threshold(1L << 30);
    mrbbc_int_new(&v, 0);
    mrbbc_def_table_slice(&cls, methods, info, 0, 1, &v, 0);
    before = mrbbc_gc_count();
    mrbbc_def_table_slice(&cls, methods, info, 1, 1, &v, 0);
    check(mrbbc_gc_count() == before, "adjacent definitions share one run", mrbbc_gc_count() - before);
    mrbbc_def_table_slice(&cls, methods, info, 3, 1, &v, 0);
    check(mrbbc_gc_count() == before + 1, "a gap starts a run", mrbbc_gc_count() - before);
    mrbbc_int_new(&v, 1);
    mrbbc_def_table_slice(&cls, methods, info, 4, 1, &v, 0);
    check(mrbbc_gc_count() == before + 1, "a second visibility continues the run", mrbbc_gc_count() - before);
    mrbbc_int_new(&v, 2);
    mrbbc_def_table_slice(&cls, methods, info, 5, 1, &v, 0);
    check(mrbbc_gc_count() == before + 2, "a third visibility starts a run", mrbbc_gc_count() - before);
    mrbbc_gc_collect();
    check(mrbbc_find(&o, "slice_b", 0, 0) == 2, "the merged method survives collection", 0);
    check(!mrbbc_responds(&o, "skipped"), "a skipped definition stays absent", 0);
    check(mrbbc_find(&o, "slice_c", 0, 0) == 4, "a later slice reads its own row", 0);
  }

#if !MRBBC_GC_CONSERVATIVE
  /* GC_ARENA: with the arena on, new objects that only a C local holds (no root) survive collections until it is
   * restored; one made with it off is kept once pushed */
  {
    MV u = MRBBC_NIL_INIT;
    int ai, on;
    long base;
    mrbbc_gc_collect();
    base = mrbbc_gc_count();
    ai = mrbbc_gc_arena_save();
    on = mrbbc_gc_arena_auto(1);
    for (i = 0; i < 100; i++) item_str(&u, i);
    mrbbc_gc_arena_auto(on);
    item_str(&u, 100);
    mrbbc_gc_arena_push(&u);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() >= base + 101, "the arena keeps its objects", mrbbc_gc_count() - base);
    mrbbc_gc_arena_restore(ai);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() <= base, "a restored arena lets them go", mrbbc_gc_count() - base);
  }
#endif

  mrbbc_gc_set_threshold(0);
  mrbbc_gc_leave(&gf);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "gc_test";
  mrbbc_run(body, &ret);
  if (failures != 0) return 1;
  puts("gc_test: ok");
  return 0;
}
