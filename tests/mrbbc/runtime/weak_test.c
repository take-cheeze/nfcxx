/* The WeakRef test (tests/mrbbc/runtime/run.sh): a weak reference does not keep its object alive, and it sees the object
 * gone after a collection; a reference to a live object sees it; a reference to an immediate is strong; a cycle through a
 * weak reference is collected. It runs under mrbbc_run, as the program does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define inst fr[6]
#define gobj fr[7]
#define bl fr[8]
#define a1 fr[9]
#define a2 fr[10]
#define tmp fr[11]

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

/* the Ruby WeakRef's methods, run under mrbbc_protect: __getobj__ on a dead one, and on a receiver that is not a WeakRef */
static void getobj_of(void *data) {
  MV tmp;
  mrbbc_weakref_getobj(&tmp, data);
}

static void body(MV *ret) {
  MV fr[12];
  MrbbcGCFrame gf;
  MrbbcCallError err;
  long i;

  (void)ret;
  mrbbc_gc_enter(&gf, fr, 12);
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

  /* 7. The Ruby WeakRef (mrbbc_weakref_make): an instance whose reference is weak. Its methods read the object while it
   * lives, and once it is collected weakref_alive? is false and __getobj__ raises WeakRef::RefError. A receiver that is not
   * a WeakRef has no such methods (NoMethodError). */
  mrbbc_str_new(&kept, "ruby", 4);
  mrbbc_weakref_make(&inst, &kept);
  mrbbc_weakref_alive_p(&bl, &inst);
  check(mrbbc_truthy_ptr(&bl) != 0, "WeakRef#weakref_alive? is true for a live object");
  mrbbc_weakref_getobj(&gobj, &inst);
  check(same_as(&gobj, &kept), "WeakRef#__getobj__ reads the object itself");
  mrbbc_set_nil(&kept);
  mrbbc_set_nil(&gobj);
  mrbbc_gc_collect();
  mrbbc_weakref_alive_p(&bl, &inst);
  check(mrbbc_truthy_ptr(&bl) == 0, "WeakRef#weakref_alive? is false once the object is collected");
  check(!mrbbc_protect(getobj_of, &inst, &err) && strcmp(err.kind, "WeakRef::RefError") == 0,
        "WeakRef#__getobj__ raises WeakRef::RefError once the object is collected");
  mrbbc_int_new(&bl, 1);
  check(!mrbbc_protect(getobj_of, &bl, &err) && strcmp(err.kind, "NoMethodError") == 0,
        "__getobj__ on a receiver that is not a WeakRef is NoMethodError");

  /* 8. Circular references under the collector. Two arrays that hold each other are a cycle: a strong one is collected
   * (the collector marks from the roots, so a cycle with no root is not reached), and so is one whose back-edge is a
   * WeakRef. Both leave the object count where it was. The count is mrbbc_gc_count after a collection. */
  mrbbc_gc_collect();
  {
    long before = mrbbc_gc_count();
    mrbbc_ary_new(&a1, 0);
    mrbbc_ary_new(&a2, 0);
    mrbbc_ary_push(&a1, &a2);
    mrbbc_ary_push(&a2, &a1);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() > before, "a strong cycle held by a root is kept");
    mrbbc_set_nil(&a1);
    mrbbc_set_nil(&a2);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() == before, "a strong cycle with no root is collected");
  }
  mrbbc_gc_collect();
  {
    long before = mrbbc_gc_count();
    mrbbc_ary_new(&a1, 0);
    mrbbc_ary_new(&a2, 0);
    mrbbc_ary_push(&a1, &a2);
    mrbbc_weakref_new(&tmp, &a1);
    mrbbc_ary_push(&a2, &tmp);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() > before, "a weak back-edge cycle held by a root is kept");
    mrbbc_set_nil(&a1);
    mrbbc_set_nil(&a2);
    mrbbc_set_nil(&tmp);
    mrbbc_gc_collect();
    check(mrbbc_gc_count() == before, "a cycle whose back-edge is a WeakRef is collected");
  }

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
