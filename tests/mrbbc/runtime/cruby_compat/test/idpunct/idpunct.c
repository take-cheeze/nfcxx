/* The IDs of one-character punctuation names: CRuby's ID of such a name is its char code ('-' is 45), so C code passes a char
 * constant as an ID (rb_funcall(x, '-', ...)). The layer's other IDs are above 128. Init_idpunct defines IdPunct, whose
 * methods exercise these IDs; the program app.rb prints what each returns, and CRuby's output must match the lowered one. */
#include "ruby.h"

static VALUE idp_minus(VALUE self, VALUE x, VALUE y) {
  (void)self;
  return rb_funcall(x, '-', 1, y);
}

static VALUE idp_plus(VALUE self, VALUE x, VALUE y) {
  (void)self;
  return rb_funcall(x, '+', 1, y);
}

static VALUE idp_lt(VALUE self, VALUE x, VALUE y) {
  (void)self;
  return rb_funcall(x, '<', 1, y);
}

static VALUE idp_names(VALUE self) {
  VALUE a = rb_ary_new();
  (void)self;
  rb_ary_push(a, rb_str_new_cstr(rb_id2name('-')));
  rb_ary_push(a, rb_str_new_cstr(rb_id2name('<')));
  rb_ary_push(a, rb_str_new_cstr(rb_id2name('+')));
  rb_ary_push(a, rb_str_new_cstr(rb_id2name(rb_intern("foo"))));
  return a;
}

static VALUE idp_syms(VALUE self) {
  VALUE a = rb_ary_new();
  (void)self;
  rb_ary_push(a, rb_id2sym('-'));
  rb_ary_push(a, rb_id2sym('<'));
  rb_ary_push(a, rb_id2sym(rb_intern("foo")));
  return a;
}

static VALUE idp_ids(VALUE self) {
  VALUE a = rb_ary_new();
  (void)self;
  rb_ary_push(a, rb_intern("-") == '-' ? Qtrue : Qfalse);
  rb_ary_push(a, rb_intern("<") == '<' ? Qtrue : Qfalse);
  rb_ary_push(a, rb_sym2id(rb_id2sym('+')) == '+' ? Qtrue : Qfalse);
  rb_ary_push(a, rb_to_id(rb_str_new_cstr("*")) == '*' ? Qtrue : Qfalse);
  rb_ary_push(a, rb_intern("foo") == rb_sym2id(rb_id2sym(rb_intern("foo"))) ? Qtrue : Qfalse);
  rb_ary_push(a, rb_intern("foo") == '-' ? Qtrue : Qfalse);
  rb_ary_push(a, rb_intern("-") == rb_intern("+") ? Qtrue : Qfalse);
  return a;
}

void Init_idpunct(void) {
  VALUE m = rb_define_module("IdPunct");
  rb_define_module_function(m, "minus", idp_minus, 2);
  rb_define_module_function(m, "plus", idp_plus, 2);
  rb_define_module_function(m, "lt", idp_lt, 2);
  rb_define_module_function(m, "names", idp_names, 0);
  rb_define_module_function(m, "syms", idp_syms, 0);
  rb_define_module_function(m, "ids", idp_ids, 0);
}
