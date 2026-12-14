/* The cycle report's test (run.sh builds the runtime with MRBBC_RC_CYCLES=1): two objects that refer to each other, a chain
 * that does not, and a pair whose back edge is a WeakRef are dropped and collected. Only the first is a cycle, so the report
 * (stderr, which run.sh checks) names one shape: Object -@peer-> Object. */
#include <stdio.h>
#include <stdlib.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "cycle_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "cycle_test has no program blocks");
}

static void body(MV *ret) {
  MV fr[4];
  MrbbcGCFrame f;
  long i;
  (void)ret;
  for (i = 0; i < 4; i++) mrbbc_set_nil(&fr[i]);
  mrbbc_gc_enter(&f, fr, 4);
  mrbbc_object_class(&fr[0]);
  mrbbc_alloc(&fr[1], &fr[0]);  /* a cycle: a.@peer = b, b.@peer = a */
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_setiv(&fr[1], "@peer", &fr[2]);
  mrbbc_setiv(&fr[2], "@peer", &fr[1]);
  mrbbc_alloc(&fr[1], &fr[0]);  /* a chain: c.@next = d */
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_setiv(&fr[1], "@next", &fr[2]);
  mrbbc_alloc(&fr[1], &fr[0]);  /* a weak back edge: e.@child = g, g.@owner = WeakRef(e) */
  mrbbc_alloc(&fr[2], &fr[0]);
  mrbbc_setiv(&fr[1], "@child", &fr[2]);
  mrbbc_weakref_new(&fr[3], &fr[1]);
  mrbbc_setiv(&fr[2], "@owner", &fr[3]);
  mrbbc_set_nil(&fr[1]);
  mrbbc_set_nil(&fr[2]);
  mrbbc_set_nil(&fr[3]);
  mrbbc_gc_set_threshold(1);
  mrbbc_gc_collect();
  mrbbc_gc_set_threshold(0);
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "cycle_test";
  mrbbc_run(body, &ret);
  return 0;
}
