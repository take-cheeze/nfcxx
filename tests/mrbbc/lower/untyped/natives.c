/* The untyped natives of the tests in this directory: CRuby C functions, defined by rb_define_method (never compiled here).
 * gen_names.rb --table natives.c writes their table (untyped.tsv, the lowerer's --untyped-natives): the row of each method
 * whose owner and arity the source gives, and whose function takes no block. natives_cruby.rb is the same methods in Ruby. */
#include "ruby.h"

static VALUE cVec;

static VALUE vec_dot(VALUE self, VALUE other) { (void)self; (void)other; return INT2FIX(1); }
static VALUE vec_len(VALUE self) { (void)self; return INT2FIX(2); }
static VALUE vec_secret(VALUE self) { (void)self; return Qnil; }

void Init_vec_natives(void) {
  cVec = rb_define_class("Vec", rb_cObject);
  rb_define_method(cVec, "dot", vec_dot, 1);
  rb_define_method(cVec, "len", vec_len, 0);
  rb_define_private_method(cVec, "secret", vec_secret, 0);
}
