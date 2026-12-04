/* The native half of app.rb: class Gauge, defined through the compatibility layer (tests/mrbbc/runtime/mruby_compat) before
 * the program's top level runs. Its functions read keyword arguments as mruby's C API gives them to a format without ':':
 * the Hash is the last argument (an optional 'H' here). */
#include "mruby.h"

extern "C" void mrb_irep_0(MV *ret);
static mrb_state M;

static mrb_sym sym(const char *name) { return mrb_intern_cstr(&M, name); }

static mrb_value gauge_init(mrb_state *m, mrb_value self) {
  mrb_int level = 0;
  mrb_value opts = mrb_nil_value();
  mrb_get_args(m, "i|H", &level, &opts);
  mrb_iv_set(m, self, sym("@level"), mrb_fixnum_value(level));
  mrb_iv_set(m, self, sym("@opts"), opts);
  return mrb_nil_value();
}

static mrb_value gauge_level(mrb_state *m, mrb_value self) { return mrb_iv_get(m, self, sym("@level")); }

static mrb_value gauge_option(mrb_state *m, mrb_value self) {
  mrb_sym key;
  mrb_get_args(m, "n", &key);
  mrb_value opts = mrb_iv_get(m, self, sym("@opts"));
  if (mrb_nil_p(opts)) return mrb_nil_value();
  return mrb_hash_get(m, opts, mrb_symbol_value(key));
}

/* configure(n, **opts): [n, the keyword Hash or nil] */
static mrb_value gauge_configure(mrb_state *m, mrb_value self) {
  mrb_int n = 0;
  mrb_value opts = mrb_nil_value();
  (void)self;
  mrb_get_args(m, "i|H", &n, &opts);
  mrb_value out = mrb_ary_new(m);
  mrb_ary_push(m, out, mrb_fixnum_value(n));
  mrb_ary_push(m, out, opts);
  return out;
}

static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *gauge = mrb_define_class(&M, "Gauge", M.object_class);
  mrb_define_method(&M, gauge, "initialize", gauge_init, MRB_ARGS_ARG(1, 1));
  mrb_define_method(&M, gauge, "level", gauge_level, MRB_ARGS_NONE());
  mrb_define_method(&M, gauge, "option", gauge_option, MRB_ARGS_REQ(1));
  mrb_define_method(&M, gauge, "configure", gauge_configure, MRB_ARGS_ARG(1, 1));
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  return 0;
}
