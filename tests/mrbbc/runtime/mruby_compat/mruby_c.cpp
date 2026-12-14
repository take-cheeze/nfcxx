#include "mruby.h"
#include "mruby_c.h"

extern "C" {
mrb_value nfcx_c_nil_value(void) { return mrb_nil_value(); }
mrb_value nfcx_c_true_value(void) { return mrb_true_value(); }
mrb_value nfcx_c_false_value(void) { return mrb_false_value(); }
int nfcx_c_nil_p(mrb_value v) { return mrb_nil_p(v); }
int nfcx_c_type(mrb_value v) { return mrb_type(v); }
int nfcx_c_string_p(mrb_value v) { return mrb_string_p(v); }
mrb_value nfcx_c_fixnum_value(mrb_int n) { return mrb_fixnum_value(n); }
mrb_int nfcx_c_fixnum(mrb_value v) { return static_cast<mrb_int>(mrbbc_int_require(&v)); }
mrb_value nfcx_c_int_value(mrb_state *M, mrb_int n) { return mrb_int_value(M, n); }
mrb_value nfcx_c_float_value(mrb_state *M, double d) { return mrb_float_value(M, d); }
double nfcx_c_as_float(mrb_state *M, mrb_value v) { return mrb_as_float(M, v); }
void *nfcx_c_malloc(mrb_state *M, size_t n) { return mrb_malloc(M, n); }
void nfcx_c_free(mrb_state *M, void *p) { mrb_free(M, p); }
RClass *nfcx_c_class_get(mrb_state *M, const char *name) { return mrb_class_get(M, name); }
int nfcx_c_class_defined(mrb_state *M, const char *name) { return mrb_class_defined(M, name); }
RClass *nfcx_c_define_class(mrb_state *M, const char *name, RClass *super) { return mrb_define_class(M, name, super); }
RClass *nfcx_c_define_class_under(mrb_state *M, RClass *outer, const char *name, RClass *super) { return mrb_define_class_under(M, outer, name, super); }
RClass *nfcx_c_define_module(mrb_state *M, const char *name) { return mrb_define_module(M, name); }
RClass *nfcx_c_define_module_under(mrb_state *M, RClass *outer, const char *name) { return mrb_define_module_under(M, outer, name); }
void nfcx_c_define_const(mrb_state *M, RClass *c, const char *name, mrb_value v) { mrb_define_const(M, c, name, v); }
void nfcx_c_define_method(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) { mrb_define_method(M, c, name, fn, aspec); }
void nfcx_c_define_class_method(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) { mrb_define_class_method(M, c, name, fn, aspec); }
void nfcx_c_define_module_function(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) { mrb_define_module_function(M, c, name, fn, aspec); }
void nfcx_c_define_alias(mrb_state *M, RClass *c, const char *alias_name, const char *orig_name) { mrb_define_alias(M, c, alias_name, orig_name); }
void nfcx_c_mt_init_rom(mrb_state *M, RClass *c, const mrb_mt_entry *rows, size_t n) { nfcx_mt_init_rom(M, c, rows, n); }
mrb_value nfcx_c_class_value(RClass *c) { return mrb_obj_value(c); }
mrb_value nfcx_c_object_value(RObject *o) { return mrb_obj_value(o); }
mrb_value nfcx_c_basic_value(RBasic *o) { return mrb_obj_value(o); }
mrb_sym nfcx_c_intern_cstr(mrb_state *M, const char *s) { return mrb_intern_cstr(M, s); }
mrb_value nfcx_c_iv_get(mrb_state *M, mrb_value v, mrb_sym s) { return mrb_iv_get(M, v, s); }
void nfcx_c_iv_set(mrb_state *M, mrb_value v, mrb_sym s, mrb_value x) { mrb_iv_set(M, v, s, x); }
void *nfcx_c_data_ptr(mrb_value v) { return nfcx_data_ptr(v); }
void *nfcx_c_data_get_ptr(mrb_state *M, mrb_value v, const mrb_data_type *t) { return mrb_data_get_ptr(M, v, t); }
void *nfcx_c_data_check_get_ptr(mrb_state *M, mrb_value v, const mrb_data_type *t) { return mrb_data_check_get_ptr(M, v, t); }
void nfcx_c_data_init(mrb_value v, void *p, const mrb_data_type *t) { mrb_data_init(v, p, t); }
mrb_int nfcx_c_get_args(mrb_state *M, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  mrb_int n = nfcx_get_args_v(M, fmt, ap);
  va_end(ap);
  return n;
}
mrb_value nfcx_c_get_arg1(mrb_state *M) { return mrb_get_arg1(M); }
mrb_value nfcx_c_funcall(mrb_state *M, mrb_value recv, const char *name, mrb_int argc, ...) {
  if (argc < 0 || argc > 16) mrbbc_raise("ArgumentError", "argument count outside compatibility layer limit (0..16)");
  mrb_value args[16];
  va_list ap;
  va_start(ap, argc);
  for (mrb_int i = 0; i < argc; i++) args[i] = va_arg(ap, mrb_value);
  va_end(ap);
  return mrb_funcall_argv(M, recv, mrb_intern_cstr(M, name), argc, args);
}
[[noreturn]] void nfcx_c_raise(mrb_state *M, RClass *c, const char *msg) { mrb_raise(M, c, msg); }
[[noreturn]] void nfcx_c_raisef(mrb_state *M, RClass *c, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  nfcx_raisef_impl(M, c, fmt, ap);
}
mrb_value nfcx_c_str_new(mrb_state *M, const char *p, mrb_int n) { return mrb_str_new(M, p, n); }
mrb_value nfcx_c_str_new_cstr(mrb_state *M, const char *p) { return mrb_str_new_cstr(M, p); }
mrb_value nfcx_c_str_new_static(mrb_state *M, const char *p, size_t n) { return mrb_str_new_static(M, p, n); }
char *nfcx_c_string_ptr(mrb_value v) { return RSTRING_PTR(v); }
mrb_int nfcx_c_string_len(mrb_value v) { return RSTRING_LEN(v); }
RString *nfcx_c_str_ptr(mrb_value v) { return mrb_str_ptr(v); }
int nfcx_c_str_frozen(RString *s) {
  mrb_value out;
  mrbbc_send0(&out, &s->value, MRBBC_M_FROZEN);
  return mrb_test(out);
}
void nfcx_c_str_modify(mrb_state *M, RString *s) {
  if (nfcx_c_str_frozen(s)) mrb_raise(M, mrb_class_get(M, "FrozenError"), "can't modify frozen String");
  mrbbc_str_modify(&s->value);  /* (a borrowed String's bytes are copied before the native writes them) */
}
void nfcx_c_str_resize(mrb_state *M, mrb_value v, mrb_int n) { mrb_str_resize(M, v, n); }
mrb_value nfcx_c_str_append(mrb_state *M, mrb_value v, mrb_value tail) {
  tail = mrb_obj_as_string(M, tail);
  mrb_str_cat(M, v, RSTRING_PTR(tail), RSTRING_LEN(tail));
  return v;
}
mrb_value nfcx_c_str_byte_subseq(mrb_state *M, mrb_value v, mrb_int start, mrb_int n) {
  mrb_int len = RSTRING_LEN(v);
  if (start < 0 || n < 0 || start > len || n > len - start) mrbbc_raise("IndexError", "substring outside string");
  return mrb_str_new(M, RSTRING_PTR(v) + start, n);
}
mrb_value nfcx_c_obj_as_string(mrb_state *M, mrb_value v) { return mrb_obj_as_string(M, v); }
mrb_value nfcx_c_check_string_type(mrb_state *M, mrb_value v) {
  if (mrb_string_p(v)) return v;
  if (!mrb_respond_to(M, v, mrb_intern_cstr(M, "to_str"))) return mrb_nil_value();
  v = mrb_funcall(M, v, "to_str", 0);
  if (!mrb_string_p(v)) nfcx_type_error(v, "String");
  return v;
}
mrb_value nfcx_c_string_type(mrb_state *M, mrb_value v) {
  mrb_value result = nfcx_c_check_string_type(M, v);
  if (mrb_nil_p(result)) nfcx_type_error(v, "String");
  return result;
}
const char *nfcx_c_sym_name(mrb_sym sym) { return nfcx_sym_name(sym); }
mrb_value nfcx_c_type_convert(mrb_state *M, mrb_value v, int tag, mrb_sym method) {
  const char *type = tag == MRB_TT_DATA ? "Data" : tag == MRB_TT_STRING ? "String" : tag == MRB_TT_ARRAY ? "Array"
                     : tag == MRB_TT_HASH ? "Hash" : "Object";
  return nfcx_c_convert_type(M, v, tag, type, nfcx_sym_name(method));
}
mrb_value nfcx_c_convert_type(mrb_state *M, mrb_value v, int tag, const char *type, const char *method) {
  if (mrb_type(v) == tag || (tag == MRB_TT_DATA && mrb_data_p(v))) return v;
  v = mrb_funcall(M, v, method, 0);
  if (mrb_type(v) != tag && !(tag == MRB_TT_DATA && mrb_data_p(v))) nfcx_type_error(v, type);
  return v;
}
}
