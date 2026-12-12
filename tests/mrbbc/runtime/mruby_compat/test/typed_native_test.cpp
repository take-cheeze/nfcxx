/* Typed natives (NFCX_TYPED_NATIVE, nfcx::direct; mruby_native.h): a native written once as a typed body. The boxed wrapper
 * reads its arguments with mrb_get_args and must raise what the hand-written mrb_get_args method raises; the C++ direct form
 * runs the same body on native values. Calls go through mrb_funcall, the runtime's dispatch, as native_gem_test's do; errors
 * are caught with mrb_protect_error. Built and run by run_native_gem.sh. */
#include <stdio.h>
#include <string.h>
#include "../mruby.h"

extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  mrbbc_native_user_call(id, ret, argv, blk, argc);
}
/* the lowered block dispatcher: no program blocks in this test */
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }

static mrb_state M;
static int failures = 0;
static RClass *plane_cls, *typed_cls, *hand_cls;
static int retiles = 0;

static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static mrb_sym sym(const char *name) { return mrb_intern_cstr(&M, name); }

/* ---- the worked example: Plane#ox= of the rpg-maker-clone's mruby-rgss (plane_set_ox) as a typed body ---- */

/* stands in for the Plane's retile (the body's side effect) */
static void plane_retile(mrb_state *m, mrb_value self) {
  (void)m;
  (void)self;
  retiles++;
}

/* the hand-written form of the same method, for the lines it costs: a wrapper that reads the argument and calls the body */
static mrb_value plane_set_ox_body(mrb_state *m, mrb_value self, mrb_int ox);
static mrb_value plane_set_ox_hand(mrb_state *m, mrb_value self) {
  mrb_int ox;
  mrb_get_args(m, "i", &ox);
  return plane_set_ox_body(m, self, ox);
}
static mrb_value plane_set_ox_body(mrb_state *m, mrb_value self, mrb_int ox) {
  const mrb_value cur = mrb_iv_get(m, self, sym("@ox"));
  if (mrb_fixnum_p(cur) && mrb_fixnum(cur) == ox) return self;
  mrb_iv_set(m, self, sym("@ox"), mrb_fixnum_value(ox));
  plane_retile(m, self);
  return self;
}

/* the same method, typed and registered: its wrapper is generated, and the table names it (gen_typed_natives.rb) */
NFCX_TYPED_NATIVE_IN(plane_set_ox, "TypedPlane", "ox=", (int64_t ox)) {
  const mrb_value cur = mrb_iv_get(M, self, sym("@ox"));
  if (mrb_fixnum_p(cur) && mrb_fixnum(cur) == ox) return self;
  mrb_iv_set(M, self, sym("@ox"), mrb_fixnum_value(ox));
  plane_retile(M, self);
  return self;
}

/* ---- typed natives over each supported parameter type ---- */

NFCX_TYPED_NATIVE0(num_zero) { return mrb_fixnum_value(7); }

NFCX_TYPED_NATIVE(num_twice, (int64_t n)) {
  (void)self;
  return mrb_fixnum_value(2 * n);
}

/* the same body as num_twice, behind a hand-written wrapper: the error messages must agree */
static mrb_value hand_twice(mrb_state *m, mrb_value self) {
  mrb_int n = 0;
  (void)self;
  mrb_get_args(m, "i", &n);
  return mrb_fixnum_value(2 * n);
}

NFCX_TYPED_NATIVE(num_scale, (double x)) { return mrb_float_value(M, x * 2.0); }

/* a mixed list: the format is "ifb" */
NFCX_TYPED_NATIVE(num_mix, (int64_t n, double x, bool on)) {
  (void)self;
  const double v = (double)n * x;
  return mrb_float_value(M, on ? v : -v);
}

/* ---- calls through the runtime's dispatch, with errors caught ---- */

struct call_ctx {
  mrb_value recv;
  const char *name;
  mrb_int argc;
  mrb_value a0, a1, a2;
};

static mrb_value call_body(mrb_state *m, void *ud) {
  struct call_ctx *c = (struct call_ctx *)ud;
  switch (c->argc) {
    case 0: return mrb_funcall(m, c->recv, c->name, 0);
    case 1: return mrb_funcall(m, c->recv, c->name, 1, c->a0);
    case 2: return mrb_funcall(m, c->recv, c->name, 2, c->a0, c->a1);
    default: return mrb_funcall(m, c->recv, c->name, 3, c->a0, c->a1, c->a2);
  }
}

/* the call's value, or (failed) its exception */
static mrb_value call(mrb_value recv, const char *name, mrb_int argc, mrb_value a0, mrb_value a1, mrb_value a2, mrb_bool *failed) {
  struct call_ctx c = {recv, name, argc, a0, a1, a2};
  return mrb_protect_error(&M, call_body, &c, failed);
}

/* the exception's class name and message, copied out */
static void error_text(mrb_value err, char *out, size_t n) {
  RBasic *mesg = mrb_exc_ptr(err)->mesg;
  snprintf(out, n, "%s: %s", mrb_class(&M, err)->name, mesg != NULL ? RSTRING_PTR(mrb_obj_value(mesg)) : "");
}

static mrb_value nil_value(void) { return mrb_nil_value(); }

static void entry(MV *ret) {
  mrb_value plane, typed, hand, str;
  nfcx_state_init(&M);
  plane_cls = mrb_define_class(&M, "TypedPlane", M.object_class);
  mrb_define_method(&M, plane_cls, "ox=", plane_set_ox, MRB_ARGS_REQ(1));
  mrb_define_method(&M, plane_cls, "ox_hand=", plane_set_ox_hand, MRB_ARGS_REQ(1));

  typed_cls = mrb_define_class(&M, "Typed", M.object_class);
  mrb_define_method(&M, typed_cls, "zero", num_zero, MRB_ARGS_NONE());
  mrb_define_method(&M, typed_cls, "twice", num_twice, MRB_ARGS_REQ(1));
  mrb_define_method(&M, typed_cls, "scale", num_scale, MRB_ARGS_REQ(1));
  mrb_define_method(&M, typed_cls, "mix", num_mix, MRB_ARGS_REQ(3));

  hand_cls = mrb_define_class(&M, "Hand", M.object_class);
  mrb_define_method(&M, hand_cls, "twice", hand_twice, MRB_ARGS_REQ(1));

  plane = mrb_obj_new(&M, plane_cls, 0, NULL);
  typed = mrb_obj_new(&M, typed_cls, 0, NULL);
  hand = mrb_obj_new(&M, hand_cls, 0, NULL);
  str = mrb_str_new_cstr(&M, "x");

  /* the registered form's declaration names the Ruby method the table lists (gen_typed_natives.rb) */
  check(strcmp(nfcx_typed_decl_plane_set_ox.owner, "TypedPlane") == 0 && strcmp(nfcx_typed_decl_plane_set_ox.method, "ox=") == 0,
        "NFCX_TYPED_NATIVE_IN declares its owner and method");

  /* the example: the body runs on a change only, as plane_set_ox's does */
  mrb_bool failed = 0;
  mrb_value r = call(plane, "ox=", 1, mrb_fixnum_value(5), nil_value(), nil_value(), &failed);
  check(!failed && mrb_obj_eq(&M, r, plane), "Plane#ox= returns self");
  check(mrb_fixnum(mrb_iv_get(&M, plane, sym("@ox"))) == 5 && retiles == 1, "ox= stores the value and retiles once");
  call(plane, "ox=", 1, mrb_fixnum_value(5), nil_value(), nil_value(), &failed);
  check(retiles == 1, "ox= to the same value does not retile");
  call(plane, "ox_hand=", 1, mrb_fixnum_value(6), nil_value(), nil_value(), &failed);
  check(!failed && retiles == 2, "the hand-written wrapper of the same body retiles on change");

  /* the boxed wrapper: values of each type, the format derived from the types */
  check(mrb_fixnum(call(typed, "zero", 0, nil_value(), nil_value(), nil_value(), &failed)) == 7 && !failed,
        "a body with no parameters is called with no arguments");
  check(mrb_fixnum(call(typed, "twice", 1, mrb_fixnum_value(21), nil_value(), nil_value(), &failed)) == 42 && !failed,
        "\"i\": an Integer argument reaches an int64_t parameter");
  check(mrb_float(call(typed, "scale", 1, mrb_fixnum_value(3), nil_value(), nil_value(), &failed)) == 6.0 && !failed,
        "\"f\": an Integer argument is read as a Float");
  check(mrb_float(call(typed, "scale", 1, mrb_float_value(&M, 1.5), nil_value(), nil_value(), &failed)) == 3.0 && !failed,
        "\"f\": a Float argument reaches a double parameter");
  {
    mrb_value m = call(typed, "mix", 3, mrb_fixnum_value(4), mrb_float_value(&M, 2.5), mrb_bool_value(1), &failed);
    check(!failed && mrb_float(m) == 10.0, "\"ifb\": a mixed list reads each argument in order");
    m = call(typed, "mix", 3, mrb_fixnum_value(4), mrb_float_value(&M, 2.5), mrb_bool_value(0), &failed);
    check(!failed && mrb_float(m) == -10.0, "\"b\": a false argument reaches a bool parameter as false");
  }

  /* errors: the typed wrapper's messages are the hand-written mrb_get_args method's, for each mistake */
  {
    char a[200], b[200];
    mrb_value e1 = call(typed, "twice", 0, nil_value(), nil_value(), nil_value(), &failed);
    check(failed, "a missing argument raises");
    error_text(e1, a, sizeof a);
    check(strcmp(a, "ArgumentError: wrong number of arguments (given 0, expected 1)") == 0,
          "the arity error is ArgumentError with mrb_get_args's message");
    mrb_value h1 = call(hand, "twice", 0, nil_value(), nil_value(), nil_value(), &failed);
    error_text(h1, b, sizeof b);
    check(strcmp(a, b) == 0, "the arity error matches the hand-written mrb_get_args method");

    mrb_value e2 = call(typed, "twice", 2, mrb_fixnum_value(1), mrb_fixnum_value(2), nil_value(), &failed);
    error_text(e2, a, sizeof a);
    check(failed && strcmp(a, "ArgumentError: wrong number of arguments (given 2, expected 1)") == 0,
          "an extra argument raises the same arity error");
    mrb_value e3 = call(typed, "twice", 1, str, nil_value(), nil_value(), &failed);
    check(failed, "a String for \"i\" raises");
    error_text(e3, a, sizeof a);
    mrb_value h3 = call(hand, "twice", 1, str, nil_value(), nil_value(), &failed);
    error_text(h3, b, sizeof b);
    check(strcmp(a, b) == 0, "a String for \"i\" raises what the hand-written method raises");
    printf("     (message: %s)\n", a);

    mrb_value e4 = call(typed, "scale", 1, str, nil_value(), nil_value(), &failed);
    check(failed, "a String for \"f\" raises");
    error_text(e4, a, sizeof a);
    printf("     (message: %s)\n", a);

    call(typed, "mix", 3, mrb_fixnum_value(1), mrb_fixnum_value(2), mrb_fixnum_value(3), &failed);
    check(!failed, "\"b\" takes any value: the Integer 3 is truthy");
  }

  /* the C++ direct form: the body on native values, with no mrb_get_args */
  {
    int64_t ox = 9;
    nfcx::direct<&nfcx_typed_plane_set_ox>(&M, plane, ox);
    check(mrb_fixnum(mrb_iv_get(&M, plane, sym("@ox"))) == 9 && retiles == 3,
          "nfcx::direct runs the body with an int64_t");
    nfcx::direct<&nfcx_typed_plane_set_ox>(&M, plane, ox);
    check(retiles == 3, "nfcx::direct keeps the body's no-change guard");
    check(mrb_float(nfcx::direct<&nfcx_typed_num_scale>(&M, typed, 2.25)) == 4.5, "nfcx::direct on a double body");
    check(mrb_float(nfcx::direct<&nfcx_typed_num_mix>(&M, typed, int64_t(3), 1.5, false)) == -4.5,
          "nfcx::direct on a mixed body with bool and int64_t arguments");
    check(mrb_fixnum(nfcx::direct<&nfcx_typed_num_zero>(&M, typed)) == 7, "nfcx::direct on a body with no parameters");
  }

  *ret = nil_value();
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  printf(failures ? "typed native milestone FAILED\n" : "typed native milestone OK\n");
  return failures ? 1 : 0;
}
