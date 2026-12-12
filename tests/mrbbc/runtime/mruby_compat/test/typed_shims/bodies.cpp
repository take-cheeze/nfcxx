/* Typed bodies for the shim test (typed_shim_c_test.c): each NFCX_TYPED_NATIVE_IN gets a C entry point from
 * gen_typed_natives.rb --shims, called from C with unboxed arguments. */
#include "mruby.h"
#include "mruby_native.h"

/* the result encodes every argument, so a shim that mixes them up fails the check */
NFCX_TYPED_NATIVE_IN(shim_mix, "ShimCheck", "mix", (int64_t n, double x, bool on)) {
  (void)M;
  (void)self;
  return mrb_fixnum_value(n + (on ? 1000 : 0) + static_cast<int64_t>(x));
}

NFCX_TYPED_NATIVE_IN(shim_half, "ShimCheck", "half", (double x)) {
  (void)M;
  (void)self;
  return mrb_fixnum_value(static_cast<int64_t>(x * 2.0));
}
