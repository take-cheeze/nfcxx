/* The pool gives its empty chunks back (pool_rebuild) under precise roots, after a trace and, when counting, after a drain
 * (run.sh builds it with MRBBC_NARROW_HDR=1, tracing and counting): without that, the chunks of objects that died stay. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "pool_return_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "pool_return_test has no program blocks");
}

static size_t chunks(void) {
  size_t st[12];
  mrbbc_pool_stats(st);
  return st[0];
}

/* about 1 MiB of small Strings held by fr[0], then dropped */
static void fill_and_drop(MV *fr) {
  long i;
  mrbbc_ary_new(&fr[0], 0);
  for (i = 0; i < 20000; i++) {
    mrbbc_str_new(&fr[1], "0123456789", 10);
    mrbbc_ary_push(&fr[0], &fr[1]);
  }
  mrbbc_set_nil(&fr[0]);
  mrbbc_set_nil(&fr[1]);
}

static void check(const char *what, size_t before) {
  if (chunks() > before + 4) {
    fprintf(stderr, "pool_return_test: %s: %zu chunks, %zu before\n", what, chunks(), before);
    exit(1);
  }
}

static void body(MV *ret) {
  MV fr[2];
  MrbbcGCFrame f;
  size_t before;
  long i;
  (void)ret;
  for (i = 0; i < 2; i++) fr[i].w = MRBBC_W_NIL;
  mrbbc_gc_enter(&f, fr, 2);
  mrbbc_gc_collect();
  before = chunks();
  if (before == 0) {
    fprintf(stderr, "pool_return_test: not a pool build\n");
    exit(1);
  }
  fill_and_drop(fr);
  mrbbc_gc_collect();
  check("after a collection", before);
#if defined(MRBBC_RC) && MRBBC_RC
  fill_and_drop(fr);
  for (i = 0; i < 4000; i++) mrbbc_str_new(&fr[1], "0123456789", 10);  /* a few drains, too little live for a trace */
  mrbbc_set_nil(&fr[1]);
  check("after the drains", before);
#endif
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "pool_return_test";
  mrbbc_run(body, &ret);
  printf("pool_return_test: ok\n");
  return 0;
}
