/* The native half of app.rb. The environment's CASE: early, Object has a native size before the
 * program starts; late or module, what the program does (Bag.late?). */
#include "mruby.h"
#include <stdlib.h>
#include <string.h>

extern "C" void mrb_irep_0(MV *ret);
static mrb_state M;

static bool is_case(const char *name) {
  const char *v = getenv("CASE");
  return v != NULL && strcmp(v, name) == 0;
}
static mrb_value native_size(mrb_state *, mrb_value) { return mrb_symbol_value(mrb_intern_cstr(&M, "native")); }
static mrb_value bag_push(mrb_state *m, mrb_value self) {
  mrb_value v;
  mrb_get_args(m, "o", &v);
  return v;
}
static mrb_value bag_late(mrb_state *m, mrb_value self) {
  mrb_define_method(m, m->string_class, "size", native_size, MRB_ARGS_NONE());
  return self;
}
static mrb_value bag_mod(mrb_state *m, mrb_value self) {
  mrb_define_method(m, mrb_module_get(m, "Sized"), "size", native_size, MRB_ARGS_NONE());
  return self;
}

static mrb_value marshal_dump(mrb_state *, mrb_value) { return mrb_symbol_value(mrb_intern_cstr(&M, "gem")); }

static mrb_value bag_is_late(mrb_state *, mrb_value) { return mrb_bool_value(is_case("late")); }

static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *bag = mrb_define_class(&M, "Bag", M.object_class);
  mrb_define_method(&M, bag, "size", native_size, MRB_ARGS_NONE());
  mrb_define_method(&M, bag, "push", bag_push, MRB_ARGS_REQ(1));
  mrb_define_class_method(&M, bag, "late", bag_late, MRB_ARGS_NONE());
  mrb_define_class_method(&M, bag, "late?", bag_is_late, MRB_ARGS_NONE());
  mrb_define_class_method(&M, bag, "mod", bag_mod, MRB_ARGS_NONE());
  mrb_define_module_function(&M, mrb_define_module(&M, "Marshal"), "dump", marshal_dump, MRB_ARGS_REQ(1));
  if (is_case("early")) mrb_define_method(&M, M.object_class, "size", native_size, MRB_ARGS_NONE());
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  return 0;
}
