/* The reference-count verifier's negative control (run.sh builds it with MRBBC_RC_VERIFY=1 and expects it to abort): a
 * register copy that drops its count. A String is held by an Array and by a register; the register is copied without
 * mrbbc_rc_inc_word, and both registers are then overwritten the way the lowered code overwrites them (mrbbc_rc_store_word
 * releases the value it replaces). The String's count falls below the Array's one edge, so the next collection must report
 * "RC undercount". */
#include <stdio.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_neg_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "rc_neg_test has no program blocks");
}

static void body(MV *ret) {
  MV fr[3];
  MrbbcGCFrame f;
  (void)ret;
  mrbbc_gc_enter(&f, fr, 3);
  mrbbc_ary_new(&fr[0], 0);
  mrbbc_str_new(&fr[1], "kept", 4);
  mrbbc_ary_push(&fr[0], &fr[1]);
  fr[2] = fr[1]; /* the copy whose count is dropped */
  mrbbc_rc_store_word(&fr[2], MRBBC_W_NIL);
  mrbbc_rc_store_word(&fr[1], MRBBC_W_NIL);
  mrbbc_gc_collect();
  mrbbc_gc_leave(&f);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "rc_neg_test";
  mrbbc_run(body, &ret);
  puts("rc_neg_test: no undercount reported");
  return 0;
}
