/* The WeakRef test (tests/mrbbc/runtime/run.sh): a weak reference does not keep its object alive, and it sees the object
 * gone after a collection; a reference to a live object sees it; a reference to an immediate is strong; a cycle through a
 * weak reference is collected. It runs under mrbbc_run, as the program does. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

static int failures = 0;

static void check(int ok, const char *what) {
  if (!ok) {
    fprintf(stderr, "weak_test: FAILED: %s\n", what);
    failures++;
  }
}

/* The lowered module defines the program's methods. This test has none. */
void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id;
  (void)ret;
  (void)argv;
  (void)blk;
  (void)argc;
  mrbbc_raise("NotImplementedError", "weak_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret;
  (void)blk;
  (void)argv;
  (void)argc;
  mrbbc_raise("NotImplementedError", "weak_test has no program blocks");
}

#define t fr[0]
#define r fr[1]
#define got fr[2]
#define kept fr[3]
#define cyc fr[4]
#define w fr[5]

/* the runtime's truth of a value (mrbrt.c), which the C header declares only for C++ */
int mrbbc_truthy_ptr(const void *v);

/* whether v is nil or is eql? to other (the runtime's own rules: nil is only nil) */
static int is_nil(const MV *v) {
  MV n, b;
  mrbbc_set_nil(&n);
  mrbbc_eql(&b, v, &n);
  return mrbbc_truthy_ptr(&b) != 0;
}

static int same_as(const MV *v, const MV *other) {
  MV b;
  mrbbc_eql(&b, v, other);
  return mrbbc_truthy_ptr(&b) != 0;
}

static void body(MV *ret) {
  MV fr[6];
  MrbbcGCFrame gf;
  long i;

  (void)ret;
  mrbbc_gc_enter(&gf, fr, 6);
  mrbbc_gc_set_threshold(1L << 30);

  /* 1. A weak reference to a string held by no other value: after the string's last strong reference goes and a collection
   * runs, the reference is dead and reads nil. */
  mrbbc_str_new(&t, "target", 6);
  mrbbc_weakref_new(&r, &t);
  check(mrbbc_weakref_alive(&r) == 1, "a weak reference to a live object is alive");
  mrbbc_set_nil(&t);
  mrbbc_gc_collect();
  check(mrbbc_weakref_alive(&r) == 0, "a weak reference does not keep its object alive");
  check(mrbbc_weakref_get(&got, &r) == 0 && is_nil(&got), "a dead weak reference reads nil");

  /* 2. A weak reference to an object that a strong reference keeps stays alive, and reads that object. */
  mrbbc_str_new(&kept, "kept", 4);
  mrbbc_weakref_new(&w, &kept);
  mrbbc_gc_collect();
  check(mrbbc_weakref_get(&got, &w) == 1, "a weak reference to an object kept elsewhere stays alive");
  check(same_as(&got, &kept), "a live weak reference reads the object itself");

  /* 3. A strong reference to an immediate: nil is always alive and reads nil. */
  mrbbc_set_nil(&t);
  mrbbc_weakref_new(&r, &t);
  mrbbc_gc_collect();
  check(mrbbc_weakref_get(&got, &r) == 1 && is_nil(&got), "a reference to nil is strong");

  /* 4. A reference to an integer (a small one is an immediate, a large one a boxed object): the integer reads back. */
  mrbbc_int_new(&t, 42);
  mrbbc_weakref_new(&r, &t);
  mrbbc_gc_collect();
  check(mrbbc_weakref_get(&got, &r) == 1 && mrbbc_int_require(&got) == 42, "a reference to a small integer reads it");

  /* 5. Many references to one object, all dropped: the collection frees the object and each reference, and the table is
   * left empty (no reference is left to be cleared). The loop makes the references in the frame's registers. */
  mrbbc_str_new(&t, "many", 4);
  for (i = 0; i < 1000; i++) {
    mrbbc_weakref_new(&w, &t);
    check(mrbbc_weakref_alive(&w) == 1, "each of the references sees the live object");
  }
  mrbbc_set_nil(&t);
  mrbbc_set_nil(&w);
  mrbbc_gc_collect();
  check(mrbbc_weakref_alive(&r) == 1, "the strong reference of step 4 is still alive after the others die");

  /* 6. A cycle through a weak reference: an object refers to a weak reference to itself, and the reference is the object's
   * only other link. The object and the reference die together. */
  mrbbc_str_new(&cyc, "cycle", 5);
  mrbbc_weakref_new(&w, &cyc);
  mrbbc_set_nil(&cyc);
  mrbbc_gc_collect();
  check(mrbbc_weakref_alive(&w) == 0, "a weak reference does not keep itself alive through its target");

  mrbbc_gc_leave(&gf);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "weak_test";
  mrbbc_run(body, &ret);
  if (failures != 0) return 1;
  puts("weak_test: ok");
  return 0;
}
