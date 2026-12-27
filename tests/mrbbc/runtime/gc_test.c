/* The collector's test (tests/mrbbc/runtime/run.sh): objects that die in a loop are swept and the count drops after a
 * collection; with the threshold at 1 the count stays small; and the live objects survive (an array's elements, a hash's
 * values, an instance's instance variables). It runs under mrbbc_run, as the program does. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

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

/* the names of v's ivars, newest first, joined by spaces */
static const char *ivar_names(const MV *v) {
  static char buf[4096];
  long i, n = mrbbc_ivar_count(v);
  size_t at = 0;
  buf[0] = '\0';
  for (i = 0; i < n && at < sizeof buf - 16; i++)
    at += (size_t)snprintf(buf + at, sizeof buf - at, i ? " %s" : "%s", mrbbc_ivar_name(v, i));
  return buf;
}
/* whether v's ivar name holds the integer want */
static int ivar_is(const MV *v, const char *name, int64_t want) {
  MV got;
  int64_t n;
  mrbbc_getiv(&got, v, name);
  return mrbbc_int_read(&got, &n) && n == want;
}

/* An object's ivars keep the order they were set in, whether they are in its slots (its class's layout) or past them: the
 * same names set in another order, more names than the layout holds, a removal and a set again, and copies, with
 * collections running between the sets. */
static char wide_names[300][8];
static void ivar_order(void) {
  MV fr[6], nil = MRBBC_NIL_INIT;
  MrbbcGCFrame gf;
  long i, bad;
  mrbbc_gc_enter(&gf, fr, 6);
  mrbbc_class(&fr[0], &nil, &nil, "IvarOrder", &nil);
  mrbbc_gc_set_threshold(1);
  mrbbc_alloc(&fr[1], &fr[0]);
  mrbbc_int_new(&fr[5], 1);
  mrbbc_setiv(&fr[1], "@a", &fr[5]);
  mrbbc_int_new(&fr[5], 2);
  mrbbc_setiv(&fr[1], "@b", &fr[5]);
  mrbbc_int_new(&fr[5], 3);
  mrbbc_setiv(&fr[1], "@c", &fr[5]);
  check(strcmp(ivar_names(&fr[1]), "@c @b @a") == 0, "the first instance's ivars in order", mrbbc_ivar_count(&fr[1]));
  /* the next instance has slots for @a @b @c: @c then @a is not their order, so it is ordered */
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_int_new(&fr[5], 30);
  mrbbc_setiv(&fr[2], "@c", &fr[5]);
  mrbbc_int_new(&fr[5], 10);
  mrbbc_setiv(&fr[2], "@a", &fr[5]);
  mrbbc_int_new(&fr[5], 11);
  mrbbc_setiv(&fr[2], "@a", &fr[5]);
  check(strcmp(ivar_names(&fr[2]), "@a @c") == 0, "an ordered instance keeps its order", mrbbc_ivar_count(&fr[2]));
  check(ivar_is(&fr[2], "@a", 11) && ivar_is(&fr[2], "@c", 30), "an ordered instance keeps its values", 0);
  /* slots, then one past them; a removal, and the removed name set again comes last */
  mrbbc_alloc(&fr[3], &fr[0]);
  for (i = 0; i < 4; i++) {
    static const char *const n4[] = {"@a", "@b", "@c", "@d"};
    mrbbc_int_new(&fr[5], 100 + i);
    mrbbc_setiv(&fr[3], n4[i], &fr[5]);
  }
  mrbbc_sym(&fr[4], "@b");
  mrbbc_core_extra(&fr[5], &fr[3], &nil, &fr[4], 1, MRBBC_CX_REMOVE_IVAR);
  check(strcmp(ivar_names(&fr[3]), "@d @c @a") == 0, "a removed ivar is gone", mrbbc_ivar_count(&fr[3]));
  mrbbc_int_new(&fr[5], 7);
  mrbbc_setiv(&fr[3], "@b", &fr[5]);
  check(strcmp(ivar_names(&fr[3]), "@b @d @c @a") == 0, "a removed ivar set again is the newest", 0);
  check(ivar_is(&fr[3], "@a", 100) && ivar_is(&fr[3], "@b", 7) && ivar_is(&fr[3], "@d", 103), "the values stay", 0);
  /* copies keep the order and the values */
  mrbbc_send0(&fr[4], &fr[2], MRBBC_M_DUP);
  check(strcmp(ivar_names(&fr[4]), "@a @c") == 0 && ivar_is(&fr[4], "@a", 11), "a copy of an ordered instance", 0);
  mrbbc_send0(&fr[4], &fr[3], MRBBC_M_DUP);
  check(strcmp(ivar_names(&fr[4]), "@b @d @c @a") == 0 && ivar_is(&fr[4], "@c", 102), "a copy past the slots", 0);
  mrbbc_gc_set_threshold(1L << 30);
  /* more names than a layout holds: the first instance has none of them in slots, the second all it can */
  for (i = 0; i < 300; i++) snprintf(wide_names[i], sizeof wide_names[i], "@w%ld", i);
  for (int k = 1; k <= 2; k++) {
    mrbbc_alloc(&fr[k], &fr[0]);
    for (i = 0; i < 300; i++) {
      mrbbc_int_new(&fr[5], i * k);
      mrbbc_setiv(&fr[k], wide_names[i], &fr[5]);
      if (i % 50 == 0) mrbbc_gc_collect();
    }
  }
  mrbbc_gc_collect();
  for (int k = 1; k <= 2; k++) {
    check(mrbbc_ivar_count(&fr[k]) == 300, "300 ivars", mrbbc_ivar_count(&fr[k]));
    for (i = 0, bad = 0; i < 300; i++)
      bad += !ivar_is(&fr[k], wide_names[i], i * k) || strcmp(mrbbc_ivar_name(&fr[k], 299 - i), wide_names[i]) != 0;
    check(bad == 0, "300 ivars in order with their values", bad);
  }
  mrbbc_gc_leave(&gf);
}

/* A class given its layout before it has instances (IVAR_LAYOUT): the first instance has the slots, a name the layout lacks
 * goes to the object's list, and the order of the sets is kept whichever holds them. */
static void ivar_static_order(void) {
  static const char *const names[] = {"@a", "@b", "@c"};
  MV fr[4], nil = MRBBC_NIL_INIT;
  MrbbcGCFrame gf;
  mrbbc_gc_enter(&gf, fr, 4);
  mrbbc_class(&fr[0], &nil, &nil, "IvarStatic", &nil);
  mrbbc_ivl_static(&fr[0], names, 3);
  mrbbc_gc_set_threshold(1);
  mrbbc_alloc(&fr[1], &fr[0]);
  mrbbc_int_new(&fr[3], 1);
  mrbbc_setiv(&fr[1], "@a", &fr[3]);
  mrbbc_int_new(&fr[3], 9);
  mrbbc_setiv(&fr[1], "@z", &fr[3]);
  mrbbc_int_new(&fr[3], 3);
  mrbbc_setiv(&fr[1], "@c", &fr[3]);
  check(strcmp(ivar_names(&fr[1]), "@c @z @a") == 0, "a name past the static layout keeps its place", mrbbc_ivar_count(&fr[1]));
  check(ivar_is(&fr[1], "@a", 1) && ivar_is(&fr[1], "@z", 9) && ivar_is(&fr[1], "@c", 3), "and the values", 0);
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_int_new(&fr[3], 2);
  mrbbc_setiv(&fr[2], "@b", &fr[3]);
  mrbbc_int_new(&fr[3], 1);
  mrbbc_setiv(&fr[2], "@a", &fr[3]);
  check(strcmp(ivar_names(&fr[2]), "@a @b") == 0 && ivar_is(&fr[2], "@b", 2), "the static layout out of order", 0);
  /* a class's layout is its first: a second one is ignored */
  mrbbc_ivl_static(&fr[0], names + 1, 2);
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_int_new(&fr[3], 1);
  mrbbc_setiv(&fr[2], "@a", &fr[3]);
  mrbbc_int_new(&fr[3], 2);
  mrbbc_setiv(&fr[2], "@b", &fr[3]);
  check(strcmp(ivar_names(&fr[2]), "@b @a") == 0 && ivar_is(&fr[2], "@a", 1), "the first static layout stays", 0);
  mrbbc_gc_set_threshold(1L << 30);
  mrbbc_gc_leave(&gf);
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

/* The error slots of a rescue on a split-record target (mrbbc_protect_p): a raise gives the slot a record, the frame's exit
 * frees it, and so does a raise that passes the frame. */
static void slot_raises(void *data) {
  (void)data;
  mrbbc_raise("ArgumentError", "boom");
}
static void slot_quiet(void *data) { (void)data; }
static void slot_inner(void *data) {
  MV fr[1];
  MrbbcGCFrameFull gf;
  MrbbcCallError *slot = NULL;
  (void)data;
  mrbbc_gc_enter((MrbbcGCFrame *)&gf, fr, 1);
  mrbbc_error_roots_p((MrbbcGCFrame *)&gf, &slot, &slot);
  check(mrbbc_protect_p(slot_raises, NULL, &slot) == 0 && slot != NULL, "the inner raise gave its slot a record", 0);
  mrbbc_reraise_p(&slot); /* leaves the frame: the record is freed with it */
}
static void error_slots(void) {
  MV fr[2];
  MrbbcGCFrameFull gf;
  MrbbcGCFrameFull outer;
  MrbbcCallError *slot = NULL, *first;
  mrbbc_gc_enter((MrbbcGCFrame *)&gf, fr, 2);
  mrbbc_error_roots_p((MrbbcGCFrame *)&gf, &slot, &slot);
  check(mrbbc_protect_p(slot_quiet, NULL, &slot) == 1 && slot == NULL, "a body that does not raise leaves no record", 0);
  check(mrbbc_protect_p(slot_raises, NULL, &slot) == 0 && slot != NULL && strcmp(slot->kind, "ArgumentError") == 0 &&
            strcmp(slot->message, "boom") == 0,
        "a raise gives the slot its record", 0);
  first = slot;
  mrbbc_rescue_class_p(&fr[0], &slot);
  check(mrbbc_protect_p(slot_raises, NULL, &slot) == 0 && slot == first, "a second raise reuses the record", 0);
  /* a raise out of a frame with a slot, to the protect around it */
  {
    MrbbcCallError *outer_slot = NULL;
    mrbbc_gc_enter((MrbbcGCFrame *)&outer, fr, 2);
    mrbbc_error_roots_p((MrbbcGCFrame *)&outer, &outer_slot, &outer_slot);
    check(mrbbc_protect_p(slot_inner, NULL, &outer_slot) == 0 && outer_slot != NULL &&
              strcmp(outer_slot->kind, "ArgumentError") == 0,
          "a raise past a frame with a slot reaches the protect", 0);
    mrbbc_gc_leave((MrbbcGCFrame *)&outer);
  }
  mrbbc_gc_leave((MrbbcGCFrame *)&gf);
}

#if defined(__GLIBC__) && defined(MRBBC_GC_CONSERVATIVE) && MRBBC_GC_CONSERVATIVE && !MRBBC_GC_MMTK && !defined(__SANITIZE_ADDRESS__) && !(MRBBC_VALUE == 4 && UINTPTR_MAX > 0xffffffffu)
/* The conservative pool returns a chunk whose cells are all free to malloc after a collection: a burst of small objects
 * grows the malloc'd bytes, and once only the first tenth survives the heap falls back toward the survivors, which still read
 * back whole. (The chunks are the pool's, so only the glibc total is a view of them.) */
static size_t heap_bytes(void) { return mallinfo2().uordblks; }

/* overwrites the dead stack below the caller, where a finished call's pointers would be read as roots */
static void __attribute__((noinline)) scrub_stack(void) {
  volatile char pad[32 * 1024];
  size_t i;
  for (i = 0; i < sizeof pad; i += 8) pad[i] = 0;
}

static void __attribute__((noinline)) fill_strings(MV *dst, MV *keep, long n) {
  MV str = MRBBC_NIL_INIT;
  long i;
  for (i = 0; i < n; i++) {
    item_str(&str, i);
    mrbbc_ary_push(dst, &str);
    if (i < n / 10) mrbbc_ary_push(keep, &str);
  }
}

static void pool_release(void) {
  MV fr[3], val = MRBBC_NIL_INIT;
  MrbbcGCFrame gf;
  size_t base, grown, shrunk;
  long i, bad = 0;
  mrbbc_gc_enter(&gf, fr, 3);
  mrbbc_gc_set_threshold(1L << 30);
  mrbbc_gc_collect();
  base = heap_bytes();
  mrbbc_ary_new(&fr[0], 0);
  mrbbc_ary_new(&fr[1], 0);
  fill_strings(&fr[0], &fr[1], 4000);
  grown = heap_bytes();
  check(grown > base + 64 * 1024, "the burst of strings grows the heap", (long)(grown - base));
  mrbbc_gc_collect();
  grown = heap_bytes();
  scrub_stack();
  mrbbc_ary_new(&fr[0], 0); /* drop the last nine in ten, which nothing else holds */
  mrbbc_gc_collect();
  shrunk = heap_bytes();
  check(shrunk + 32 * 1024 < grown, "emptied pool chunks go back to malloc", (long)shrunk - (long)grown);
  check(shrunk < base + (size_t)(grown - base) / 2, "the heap falls back toward the survivors", (long)shrunk - (long)base);
  for (i = 0; i < mrbbc_ary_len(&fr[1]); i++) {
    char want[32];
    mrbbc_aref(&val, &fr[1], i);
    snprintf(want, sizeof want, "item%ld", i);
    bad += strcmp(mrbbc_str_cstr_inplace(&val), want) != 0;
  }
  check(bad == 0 && mrbbc_ary_len(&fr[1]) == 400, "the survivors read back whole", bad);
  /* the freed chunks' addresses are not found by a later scan, and the pool still allocates */
  mrbbc_ary_new(&fr[2], 0);
  fill_strings(&fr[2], &fr[1], 2000);
  mrbbc_gc_collect();
  for (i = 0; i < 2000; i++) {
    char want[32];
    mrbbc_aref(&val, &fr[2], i);
    snprintf(want, sizeof want, "item%ld", i);
    bad += strcmp(mrbbc_str_cstr_inplace(&val), want) != 0;
  }
  check(bad == 0, "strings made after the release read back whole", bad);
  mrbbc_gc_set_threshold(0);
  mrbbc_gc_leave(&gf);
}

/* POOL_NATIVE: a program's own block carved from a free pool cell survives collections until freed, and a malloc'd pointer
 * is not the pool's */
static void pool_native(void) {
  MV fr[2];
  MrbbcGCFrame gf;
  unsigned char *blocks[64];
  int i, served = 0, whole_n = 0, freed_n = 0;
  void *plain = malloc(32);
  mrbbc_gc_enter(&gf, fr, 2);
  mrbbc_gc_set_threshold(1L << 30);
  mrbbc_ary_new(&fr[0], 0);
  mrbbc_ary_new(&fr[1], 0);
  fill_strings(&fr[0], &fr[1], 4000);
  scrub_stack();
  mrbbc_ary_new(&fr[0], 0); /* the nine in ten that nothing holds: free cells between the survivors */
  mrbbc_gc_collect();
  for (i = 0; i < 64; i++) {
    blocks[i] = mrbbc_pool_native_alloc(40 + (size_t)i * 4);
    if (blocks[i] != NULL) {
      memset(blocks[i], i + 1, 40 + (size_t)i * 4);
      served++;
    }
  }
  check(served >= 8, "free pool cells serve small program blocks", served);
  mrbbc_gc_collect();
  mrbbc_gc_collect();
  for (i = 0; i < 64; i++) {
    size_t j, n = 40 + (size_t)i * 4;
    int whole = blocks[i] != NULL;
    for (j = 0; whole && j < n; j++) whole = blocks[i][j] == i + 1;
    whole_n += whole;
  }
  check(whole_n == served, "the blocks survive collections whole", whole_n);
  for (i = 0; i < 64; i++) freed_n += blocks[i] != NULL && mrbbc_pool_native_free(blocks[i]);
  check(freed_n == served, "each block is the pool's to free", freed_n);
  check(mrbbc_pool_native_free(plain) == 0, "a malloc'd block is not the pool's", 0);
  free(plain);
  check(mrbbc_pool_native_alloc(100000) == NULL, "a block past the pool's cells is refused", 0);
  mrbbc_gc_collect();
  mrbbc_gc_set_threshold(0);
  mrbbc_gc_leave(&gf);
}
#endif

#if !MRBBC_GC_CONSERVATIVE /* (a stale word on the stack may keep a tree: the counts are not exact) */
/* dst = a frozen Array of n frozen Strings */
static void frozen_strings(MV *dst, long n) {
  MrbbcGCFrame gf;
  MV kept[2];
  long i;
  mrbbc_gc_enter(&gf, kept, 2);
  mrbbc_ary_new(&kept[0], 0);
  for (i = 0; i < n; i++) {
    item_str(&kept[1], i);
    mrbbc_send0(&kept[1], &kept[1], MRBBC_M_FREEZE);
    mrbbc_ary_push(&kept[0], &kept[1]);
  }
  mrbbc_send0(dst, &kept[0], MRBBC_M_FREEZE);
  mrbbc_gc_leave(&gf);
}

/* Frozen trees ("Tenured objects" in mrbrt.c): they and what is stored in them by the runtime live on, and a dead one is freed,
 * by a full collection and, when many die, by those of the threshold. */
static void frozen_trees(void) {
  MrbbcGCFrame gf;
  MV kept[4], nil = MRBBC_NIL_INIT;
  int64_t n = -1;
  long base, i, most = 0;
  mrbbc_gc_enter(&gf, kept, 4);
  mrbbc_gc_set_threshold(0);
  mrbbc_gc_collect();
  base = mrbbc_gc_count();
  frozen_strings(&kept[0], 1000);
  for (i = 0; i < 3; i++) {
    mrbbc_gc_collect();
    check(mrbbc_gc_count() >= base + 1001, "a frozen tree lives", mrbbc_gc_count() - base);
  }
  mrbbc_int_new(&kept[1], 999);
  mrbbc_getidx(&kept[1], &kept[0], &kept[1]);
  mrbbc_send0(&kept[1], &kept[1], MRBBC_M_BYTESIZE);
  check(mrbbc_int_read(&kept[1], &n) && n == 7, "a frozen tree's leaf", (long)n);
  kept[0] = kept[1] = nil;
  mrbbc_gc_collect();
  check(mrbbc_gc_count() <= base + 2, "a dead frozen tree is freed", mrbbc_gc_count() - base);
  /* 400 trees of about 1000 objects, one alive at a time: far more than the automatic threshold lets pile up twice */
  for (i = 0; i < 400; i++) {
    frozen_strings(&kept[0], 1000);
    if (mrbbc_gc_count() > most) most = mrbbc_gc_count();
  }
  check(most < base + 400000, "dead frozen trees are freed as others are made", most - base);
  kept[0] = nil;
  mrbbc_gc_collect();
  check(mrbbc_gc_count() <= base + 2, "the last frozen tree is freed", mrbbc_gc_count() - base);
  mrbbc_gc_leave(&gf);
}
#endif

static void body(MV *ret) {
  MV fr[10];
  MrbbcGCFrame gf;
  long i, before, after, peak = 0;

  (void)ret;
  error_slots();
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
  check(mrbbc_kw_flag(&h) == 0, "the hash lost its key", 0);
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

  ivar_order();
  ivar_static_order();
#if !MRBBC_GC_CONSERVATIVE
  frozen_trees();
#endif
#if defined(__GLIBC__) && defined(MRBBC_GC_CONSERVATIVE) && MRBBC_GC_CONSERVATIVE && !MRBBC_GC_MMTK && !defined(__SANITIZE_ADDRESS__) && !(MRBBC_VALUE == 4 && UINTPTR_MAX > 0xffffffffu)
  pool_release();
  pool_native();
#endif

#if !MRBBC_GC_CONSERVATIVE && !(defined(MRBBC_RC_COUNTING) && MRBBC_RC_COUNTING)
  /* the natives' arena (mrbbc_arena_keep): a value only a C local holds survives collections until the arena is restored */
  {
    MV u = MRBBC_NIL_INIT;
    long ai, base;
    mrbbc_gc_collect();
    base = mrbbc_gc_count();
    ai = mrbbc_arena_save();
    for (i = 0; i < 100; i++) {
      item_str(&u, i);
      mrbbc_arena_keep(&u);
    }
    mrbbc_gc_collect();
    check(mrbbc_gc_count() >= base + 100, "the arena keeps its values", mrbbc_gc_count() - base);
    mrbbc_arena_restore(ai);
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
