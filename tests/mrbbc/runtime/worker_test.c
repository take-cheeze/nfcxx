/* The worker threads' test (tests/mrbbc/runtime/run.sh, with -DMRBBC_THREADS=1): workers read an Array of the thread that
 * started them and each makes an Array and Strings of its own; after the joins the starter owns those objects: they survive
 * its collections while it holds them, with their contents, and a worker's error comes back as its join's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mrbrt.h"

static int failures = 0;
static void check(int ok, const char *what) {
  if (!ok) {
    fprintf(stderr, "worker_test: FAILED: %s\n", what);
    failures++;
  }
}

/* The lowered module defines the program's methods. This test has none. */
void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "worker_test has no program methods");
}
void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "worker_test has no program blocks");
}

#define WORKERS 8
#define ITEMS 20000
#define BIGS 200
typedef struct Job { const MV *shared; long k; int fail; } Job;

int mrbbc_truthy_ptr(const void *v); /* (mrbrt.c; the C header declares it only for C++) */
static int same_as(const MV *v, const MV *other) {
  MV b;
  mrbbc_eql(&b, v, other);
  return mrbbc_truthy_ptr(&b) != 0;
}

/* the worker: [k, a copy of shared (an Array), "w<k>-<i>" for each i, BIGS long Strings] */
static void job(MV *ret, void *data) {
  Job *j = data;
  MV fr[4];
  MrbbcGCFrame gf;
  long i, n;
  char text[64], *big;
  mrbbc_gc_enter(&gf, fr, 4);
  mrbbc_ary_new(&fr[0], 0);
  mrbbc_int_new(&fr[1], j->k);
  mrbbc_ary_push(&fr[0], &fr[1]);
  mrbbc_ary_new(&fr[3], 0);
  n = mrbbc_ary_len(j->shared);
  for (i = 0; i < n; i++) {
    mrbbc_int_new(&fr[1], i);
    mrbbc_getidx(&fr[2], j->shared, &fr[1]);
    mrbbc_ary_push(&fr[3], &fr[2]);
  }
  mrbbc_ary_push(&fr[0], &fr[3]);
  for (i = 0; i < ITEMS; i++) {
    snprintf(text, sizeof text, "w%ld-%ld", j->k, i);
    mrbbc_str_new(&fr[1], text, (long)strlen(text));
    mrbbc_ary_push(&fr[0], &fr[1]);
  }
  big = malloc(5000);
  memset(big, 'a' + (int)j->k, 5000);
  for (i = 0; i < BIGS; i++) {
    mrbbc_str_new(&fr[1], big, 5000);
    mrbbc_ary_push(&fr[0], &fr[1]);
  }
  free(big);
  /* objects too big for the pool (a heap frame of 100 values is one), garbage as soon as they are left: the starter frees them */
  for (i = 0; i < BIGS; i++) {
    MrbbcGCFrameFull hf;
    MV *slots = mrbbc_gc_enter_heap((MrbbcGCFrame *)&hf, 100);
    mrbbc_int_new(&slots[99], i);
    mrbbc_gc_leave((MrbbcGCFrame *)&hf);
  }
  if (j->fail) mrbbc_raise("ArgumentError", "the worker's own error");
  *ret = fr[0];
  mrbbc_gc_leave(&gf);
}

static void body(MV *ret) {
  MV fr[WORKERS + 4];
  MrbbcGCFrame gf;
  MrbbcWorker *w[WORKERS];
  MrbbcCallError error;
  Job jobs[WORKERS];
  long i, k, baseline, held;
  char text[64], *big;
  mrbbc_gc_enter(&gf, fr, WORKERS + 4);
  mrbbc_error_roots(&gf, &error, &error);
  check(mrbbc_workers_available(), "this build has workers");
  mrbbc_ary_new(&fr[0], 0);
  for (i = 0; i < 1000; i++) {
    mrbbc_int_new(&fr[1], i * 3);
    mrbbc_ary_push(&fr[0], &fr[1]);
  }
  /* (the first start makes the classes the runtime otherwise makes at their first use: before the count) */
  {
    Job none = {&fr[0], 0, 0};
    check(mrbbc_worker_join(mrbbc_worker_start(job, &none), &fr[1], &error), "a first worker");
    mrbbc_set_nil(&fr[1]);
  }
  mrbbc_gc_collect();
  baseline = mrbbc_gc_count();
  for (k = 0; k < WORKERS; k++) {
    jobs[k].shared = &fr[0];
    jobs[k].k = k;
    jobs[k].fail = k == WORKERS - 1;
    w[k] = mrbbc_worker_start(job, &jobs[k]);
  }
  /* while they run the starter makes garbage and asks for collections, which wait for the joins: the workers read its Array */
  held = mrbbc_gc_count();
  for (i = 0; i < 20000; i++) {
    mrbbc_str_new(&fr[1], "garbage of the starter", 22);
    if (i % 1000 == 0) mrbbc_gc_collect();
  }
  check(mrbbc_gc_count() >= held + 20000, "no collection of the starter while workers run");
  for (k = 0; k < WORKERS; k++) {
    int ok = mrbbc_worker_join(w[k], &fr[4 + k], &error);
    if (k == WORKERS - 1) {
      check(!ok, "the last worker raised");
      check(strstr(error.message, "the worker's own error") != NULL, "its error's message");
    } else {
      check(ok, "a worker returned");
    }
  }
  /* the starter collects, and makes garbage of its own between the collections: the adopted objects are swept with the rest */
  for (i = 0; i < 3; i++) {
    long g;
    mrbbc_gc_collect();
    for (g = 0; g < 50000; g++) mrbbc_str_new(&fr[1], "garbage of the starter", 22);
  }
  mrbbc_gc_collect();
  for (k = 0; k < WORKERS - 1; k++) {
    check(mrbbc_ary_len(&fr[4 + k]) == ITEMS + BIGS + 2, "the result's length");
    mrbbc_int_new(&fr[1], 0);
    mrbbc_getidx(&fr[2], &fr[4 + k], &fr[1]);
    mrbbc_int_new(&fr[3], k);
    check(same_as(&fr[2], &fr[3]), "the worker's number");
    mrbbc_int_new(&fr[1], 1);
    mrbbc_getidx(&fr[2], &fr[4 + k], &fr[1]);
    check(same_as(&fr[2], &fr[0]), "the copy of the shared Array");
    for (i = 0; i < ITEMS; i += 997) {
      mrbbc_int_new(&fr[1], i + 2);
      mrbbc_getidx(&fr[2], &fr[4 + k], &fr[1]);
      snprintf(text, sizeof text, "w%ld-%ld", k, i);
      mrbbc_str_new(&fr[3], text, (long)strlen(text));
      check(same_as(&fr[2], &fr[3]), "a String of a worker");
    }
    big = malloc(5000);
    memset(big, 'a' + (int)k, 5000);
    mrbbc_str_new(&fr[3], big, 5000);
    free(big);
    for (i = 0; i < BIGS; i += 37) {
      mrbbc_int_new(&fr[1], ITEMS + 2 + i);
      mrbbc_getidx(&fr[2], &fr[4 + k], &fr[1]);
      check(same_as(&fr[2], &fr[3]), "a big String of a worker");
    }
  }
  /* dropped: the next collection frees them (the count of live objects falls by at least the Strings) */
  {
    long before, after;
    mrbbc_set_nil(&fr[2]);
    mrbbc_set_nil(&fr[3]);
    mrbbc_gc_collect();
    before = mrbbc_gc_count();
    for (k = 0; k < WORKERS; k++) mrbbc_set_nil(&fr[4 + k]);
    mrbbc_set_nil(&error.exception);
    mrbbc_gc_collect();
    after = mrbbc_gc_count();
    check(before - after >= (long)(WORKERS - 1) * (ITEMS + BIGS), "the workers' objects are freed once dropped");
    check(after <= baseline + 64, "nothing of the workers is left, the big objects included");
  }
  mrbbc_set_nil(ret);
  mrbbc_gc_leave(&gf);
}

int main(void) {
  MV ret;
  mrbbc_run(body, &ret);
  if (failures == 0) puts("worker_test: ok");
  return failures != 0;
}
