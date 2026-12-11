/* The API functions the layer added in its batch of the closed-world audit: rb_range_beg_len, rb_mutex_synchronize,
 * rb_check_funcall, rb_str_succ, rb_f_sprintf, rb_module_new and rb_proc_arity.
 * Init_apinext defines ApiNext, whose methods call them; app.rb prints what each returns, and CRuby's output must match. */
#include "ruby.h"

static VALUE an_range_beg_len(VALUE self, VALUE range, VALUE len, VALUE err) {
  long beg = 0, n = 0;
  VALUE res;
  (void)self;
  res = rb_range_beg_len(range, &beg, &n, NUM2LONG(len), NUM2INT(err));
  if (res != Qtrue) return res;
  return rb_ary_new_from_args(2, LONG2NUM(beg), LONG2NUM(n));
}

static VALUE an_sync_call(VALUE blk) {
  return rb_funcall(blk, rb_intern("call"), 0);
}

static VALUE an_synchronize(VALUE self, VALUE mutex) {
  (void)self;
  return rb_mutex_synchronize(mutex, an_sync_call, rb_block_proc());
}

/* (recv, :name, *args): the result, or the string "undef" when recv does not respond to name */
static VALUE an_check_funcall(int argc, VALUE *argv, VALUE self) {
  VALUE r;
  (void)self;
  r = rb_check_funcall(argv[0], SYM2ID(argv[1]), argc - 2, argv + 2);
  if (r == Qundef) return rb_str_new_cstr("undef");
  return r;
}

static VALUE an_succ(VALUE self, VALUE str) {
  (void)self;
  return rb_str_succ(str);
}

static VALUE an_format(int argc, VALUE *argv, VALUE self) {
  (void)self;
  return rb_f_sprintf(argc, argv);
}

static VALUE an_module(VALUE self) {
  (void)self;
  return rb_module_new();
}

static VALUE an_arity(VALUE self, VALUE proc) {
  (void)self;
  return INT2FIX(rb_proc_arity(proc));
}

void Init_apinext(void) {
  VALUE m = rb_define_module("ApiNext");
  rb_define_module_function(m, "range_beg_len", an_range_beg_len, 3);
  rb_define_module_function(m, "synchronize", an_synchronize, 1);
  rb_define_module_function(m, "check_funcall", an_check_funcall, -1);
  rb_define_module_function(m, "succ", an_succ, 1);
  rb_define_module_function(m, "format", an_format, -1);
  rb_define_module_function(m, "module", an_module, 0);
  rb_define_module_function(m, "arity", an_arity, 1);
}
