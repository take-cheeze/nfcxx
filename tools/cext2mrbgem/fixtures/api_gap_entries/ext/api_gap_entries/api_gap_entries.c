#include <ruby.h>
static VALUE mGap;

static VALUE gap_clone(VALUE self, VALUE obj) { return rb_obj_clone(obj); }
static VALUE gap_array(VALUE self, VALUE obj) { return rb_check_array_type(obj); }
static VALUE gap_size(VALUE self, VALUE h) { return ULONG2NUM(rb_hash_size_num(h)); }
static VALUE gap_str(VALUE self, VALUE s) { return rb_str_new4(s); }
static VALUE gap_cvar(VALUE self, VALUE klass) { return rb_cvar_get(klass, rb_intern("@@x")); }
static VALUE gap_resize(VALUE self, VALUE a) { return rb_ary_resize(a, 2); }
static VALUE gap_const(VALUE self, VALUE m) { rb_const_remove(m, rb_intern("X")); return Qnil; }

void Init_api_gap_entries(void) {
    mGap = rb_define_module("GapEntries");
    rb_define_module_function(mGap, "clone", gap_clone, 1);
    rb_define_module_function(mGap, "array", gap_array, 1);
    rb_define_module_function(mGap, "size", gap_size, 1);
    rb_define_module_function(mGap, "str", gap_str, 1);
    rb_define_module_function(mGap, "cvar", gap_cvar, 1);
    rb_define_module_function(mGap, "resize", gap_resize, 1);
    rb_define_module_function(mGap, "const", gap_const, 1);
}
