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

static mrb_value marshal_dump(mrb_state *m, mrb_value) {
  mrb_value v = counter_value(m, mrb_get_argv(m)[0]);
  char text[32];
  snprintf(text, sizeof text, "Counter %ld", (long)mrb_fixnum(v));
  return mrb_str_new_cstr(m, text);
}

static mrb_value marshal_load(mrb_state *m, mrb_value) {
  char *text;
  mrb_get_args(m, "z", &text);
  mrb_value start = mrb_fixnum_value(atoi(text));
  return mrb_obj_new(m, mrb_class_get(m, "Counter"), 1, &start);
}

/* Holder keeps an Array in a foreign value whose mark callback reads it through the runtime's accessors while the
 * collector marks. The Array is a literal of the lowered code whose Float items it stored unboxed (mrbbc-pathb.md, "Float
 * items of Arrays"): the read must not box them in the middle of a collection, whose sweep would free the boxes. */
struct holder {
  MV ary;
  long marks;
};
static const char holder_domain = 'H';
static void holder_release(void *p) { free(p); }
static void holder_mark(void *p) {
  /* reads the items (their tags) and marks only the Array: an item boxed here, after the collector traced the Array (the
   * program's register holds it too), would be marked by no one */
  holder *h = (holder *)p;
  long n = mrbbc_ary_len(&h->ary), i, ints = 0;
  for (i = 0; i < n; i++) {
    MV e;
    mrbbc_ary_elt(&e, &h->ary, i);
    if (mrbbc_tag(&e) == MRBBC_INT) ints++;
  }
  h->marks += 1 + ints;
  mrbbc_gc_mark(&h->ary);
}
static holder *holder_of(mrb_value self) {
  MV box;
  mrbbc_getiv(&box, &self, "__holder");
  return (holder *)mrbbc_foreign_data(&box, &holder_domain);
}
static mrb_value holder_init(mrb_state *m, mrb_value self) {
  mrb_value ary;
  MV box;
  mrb_get_args(m, "o", &ary);
  holder *h = (holder *)malloc(sizeof *h);
  h->ary = ary;
  h->marks = 0;
  mrbbc_foreign_new_marked(&box, &holder_domain, h, holder_release, holder_mark);
  mrbbc_setiv(&self, "__holder", &box);
  return mrb_nil_value();
}
static mrb_value holder_collect(mrb_state *m, mrb_value self) {
  (void)m;
  (void)self;
  mrbbc_gc_collect();
  return mrb_nil_value();
}
static mrb_value holder_marked(mrb_state *m, mrb_value self) {
  (void)m;
  return mrb_bool_value(holder_of(self)->marks > 0);
}

static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *counter = mrb_define_class(&M, "Counter", M.object_class);
  mrb_define_method(&M, counter, "initialize", counter_init, MRB_ARGS_ARG(1, 1));
  mrb_define_method(&M, counter, "add", counter_add, MRB_ARGS_REQ(1));
  mrb_define_method(&M, counter, "value", counter_value, MRB_ARGS_NONE());
  mrb_define_method(&M, counter, "visit", counter_visit, MRB_ARGS_BLOCK());
  RClass *holder_c = mrb_define_class(&M, "Holder", M.object_class);
  mrb_define_method(&M, holder_c, "initialize", holder_init, MRB_ARGS_REQ(1));
  mrb_define_method(&M, holder_c, "collect", holder_collect, MRB_ARGS_NONE());
  mrb_define_method(&M, holder_c, "marked", holder_marked, MRB_ARGS_NONE());
  RClass *marshal = mrb_define_module(&M, "Marshal");
  mrb_define_module_function(&M, marshal, "dump", marshal_dump, MRB_ARGS_REQ(1));
  mrb_define_module_function(&M, marshal, "load", marshal_load, MRB_ARGS_REQ(1));
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  return 0;
}
