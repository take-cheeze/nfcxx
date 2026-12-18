/* Runs the lowered program three times, as an embedder that keeps its runtime does (mrbrt.h, mrbbc_run_status). */
#include <stdio.h>
#include "mrbrt.h"

void mrb_irep_0(MV *ret);

int main(void) {
  int i;
  MV v;
  mrbbc_int_new(&v, 13);
  mrbbc_setconst_object("HOSTK", &v);
  for (i = 0; i < 3; i++) {
    MrbbcCallError error;
    MV ret = {0};
    if (mrbbc_run_status(mrb_irep_0, &ret, &error) != MRBBC_RUN_OK) {
      printf("run %d: %s: %s\n", i, error.kind, error.message);
      return 1;
    }
  }
  return 0;
}
