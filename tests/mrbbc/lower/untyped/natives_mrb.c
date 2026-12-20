/* The mruby natives of the derived-row tests in this directory (never compiled here): mrb_define_method rows whose
 * mrb_get_args format gives their arity and parameter types. gen_names.rb --table writes their rows with the CRuby ones
 * (natives.c): calc_add ("ii"), calc_scale ("|i"), calc_flag ("b") and calc_half ("f") are typed rows, calc_spread ("*"), calc_each ("&")
 * and calc_mismatch (a format "i" under MRB_ARGS_REQ(2), which disagrees with it) are refused. natives_cruby.rb has the
 * CRuby stand-ins of the same methods, so a program's expected value is CRuby's run. */
#include "mruby.h"

mrb_value calc_add(mrb_state *M, mrb_value self) {
  mrb_int a, b;
  (void)self;
  mrb_get_args(M, "ii", &a, &b);
  return mrb_fixnum_value(a + b);
}

mrb_value calc_scale(mrb_state *M, mrb_value self) {
  mrb_int n = 1;
  (void)self;
  mrb_get_args(M, "|i", &n);
  return mrb_fixnum_value(n * 2);
}

mrb_value calc_flag(mrb_state *M, mrb_value self) {
  mrb_bool f;
  (void)self;
  mrb_get_args(M, "b", &f);
  return mrb_fixnum_value(f ? 1 : 0);
}

mrb_value calc_half(mrb_state *M, mrb_value self) {
  double x;
  (void)self;
  mrb_get_args(M, "f", &x);
  return mrb_fixnum_value((mrb_int)(x * 2));
}

mrb_value calc_spread(mrb_state *M, mrb_value self) {
  mrb_value *xs;
  mrb_int n;
  (void)self;
  mrb_get_args(M, "*", &xs, &n);
  return mrb_fixnum_value(n);
}

mrb_value calc_each(mrb_state *M, mrb_value self) {
  mrb_value blk;
  (void)self;
  mrb_get_args(M, "&", &blk);
  return mrb_fixnum_value(mrb_nil_p(blk) ? 0 : 1);
}

mrb_value calc_mismatch(mrb_state *M, mrb_value self) {
  mrb_int a;
  (void)self;
  mrb_get_args(M, "i", &a);
  return mrb_fixnum_value(a);
}

void init_calc_natives(mrb_state *M) {
  RClass *calc = mrb_define_class(M, "Calc", M->object_class);
  mrb_define_method(M, calc, "add", calc_add, MRB_ARGS_REQ(2));
  mrb_define_method(M, calc, "scale", calc_scale, MRB_ARGS_OPT(1));
  mrb_define_method(M, calc, "flag", calc_flag, MRB_ARGS_REQ(1));
  mrb_define_method(M, calc, "half", calc_half, MRB_ARGS_REQ(1));
  mrb_define_method(M, calc, "spread", calc_spread, MRB_ARGS_ANY());
  mrb_define_method(M, calc, "each_blk", calc_each, MRB_ARGS_BLOCK());
  mrb_define_method(M, calc, "mismatch", calc_mismatch, MRB_ARGS_REQ(2));
}
