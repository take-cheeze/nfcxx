/* The typed natives the cases call (run.sh makes the table from this directory). Each body is pure: its result encodes its
 * argument, so the value a case prints shows which entry point ran. */
#include "mruby.h"
#include "mruby_native.h"

NFCX_TYPED_NATIVE_IN(plane_scale, "TypedPlane", "scale", (int64_t n)) {
  (void)M;
  (void)self;
  return mrb_fixnum_value(2 * n);
}

NFCX_TYPED_NATIVE_IN(plane_half, "TypedPlane", "half", (double x)) {
  (void)M;
  (void)self;
  return mrb_fixnum_value(static_cast<int64_t>(x * 2.0));
}

NFCX_TYPED_NATIVE_IN(plane_flag, "TypedPlane", "flag", (bool on)) {
  (void)M;
  (void)self;
  return mrb_fixnum_value(on ? 7 : 3);
}
