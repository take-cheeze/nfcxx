/* The native half of app.rb: class Counter, defined through the compatibility layer before the program's top level runs.
 * The lowered program calls its methods through mrbbc_native_user_call (see run_native_program.sh). */
#include "../../mruby.h"

extern "C" void mrb_irep_0(MV *ret);
static mrb_state M;

static mrb_sym sym(const char *name) { return mrb_intern_cstr(&M, name); }

static mrb_value counter_init(mrb_state *m, mrb_value self) {
  mrb_int start = 0, step = 1;
  mrb_get_args(m, "i|i", &start, &step);
  /* a native method runs once per call (a second run here would reset the counter) */
  if (!mrb_nil_p(mrb_iv_get(m, self, sym("@value")))) mrb_raise(m, mrb_class_get(m, "RuntimeError"), "initialize ran twice");
  mrb_iv_set(m, self, sym("@value"), mrb_fixnum_value(start));
  mrb_iv_set(m, self, sym("@step"), mrb_fixnum_value(step));
  return mrb_nil_value();
}

static mrb_value counter_add(mrb_state *m, mrb_value self) {
  if (mrb_get_argc(m) != 1) mrb_raise(m, mrb_class_get(m, "ArgumentError"), "expected one argument");
  mrb_int n = mrb_as_int(m, mrb_get_argv(m)[0]);
  mrb_int v = mrb_fixnum(mrb_iv_get(m, self, sym("@value")));
  mrb_int s = mrb_fixnum(mrb_iv_get(m, self, sym("@step")));
  mrb_iv_set(m, self, sym("@value"), mrb_fixnum_value(v + n * s));
  return self;
}

static mrb_value counter_value(mrb_state *m, mrb_value self) { return mrb_iv_get(m, self, sym("@value")); }

static mrb_value counter_visit(mrb_state *m, mrb_value self) {
  mrb_value blk;
  mrb_get_args(m, "&", &blk);
  return mrb_yield(m, blk, counter_value(m, self));
}

static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *counter = mrb_define_class(&M, "Counter", M.object_class);
  mrb_define_method(&M, counter, "initialize", counter_init, MRB_ARGS_ARG(1, 1));
  mrb_define_method(&M, counter, "add", counter_add, MRB_ARGS_REQ(1));
  mrb_define_method(&M, counter, "value", counter_value, MRB_ARGS_NONE());
  mrb_define_method(&M, counter, "visit", counter_visit, MRB_ARGS_BLOCK());
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  return 0;
}
