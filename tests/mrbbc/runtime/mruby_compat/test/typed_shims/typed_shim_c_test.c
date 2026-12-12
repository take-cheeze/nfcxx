/* The generated C shims of typed natives (gen_typed_natives.rb --shims) called from C with unboxed arguments: the
 * prototypes in nfcx_typed_shims.h, the definitions in bodies.cpp's typed bodies. The shim writes the result to ret and
 * reads self, and a bool argument crosses as an int. Built and run by run_native_gem.sh. */
#include <stdio.h>
#include <stdlib.h>
#include "mrbrt.h"
#include "nfcx_typed_shims.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  abort();
}
void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  abort();
}

static int failures = 0;

static void check(int ok, const char *what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

int main(void) {
  /* the bodies do not read self; a nil one is the static initializer's word (mrbrt.h) */
  MV self = MRBBC_NIL_INIT, ret = MRBBC_NIL_INIT;
  nfcx_shim_shim_mix(&ret, &self, 40, 2.0, 1);
  check(mrbbc_int_require(&ret) == 1042, "mix: integer, float and true argument all reach the body");
  nfcx_shim_shim_mix(&ret, &self, 40, 2.0, 0);
  check(mrbbc_int_require(&ret) == 42, "mix: false argument reads as false");
  nfcx_shim_shim_half(&ret, &self, 3.5);
  check(mrbbc_int_require(&ret) == 7, "half: a double argument");
  printf("%s\n", failures == 0 ? "typed shim milestone OK" : "typed shim FAILED");
  return failures == 0 ? 0 : 1;
}
