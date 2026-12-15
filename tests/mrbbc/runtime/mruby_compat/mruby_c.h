/* The C native-gem API. Implementations share the C++ bridge's registry and argument frames. */
#ifndef NFCX_MRUBY_C_H
#define NFCX_MRUBY_C_H
#include <limits.h>
#include <stdio.h>
#include "mruby_types.h"
#include "nfcx_presym_table.h"

#ifndef __cplusplus
#define MRUBY_RELEASE_NO 40000
#define MRB_INT_MAX NFCX_MRB_INT_MAX
#define MRB_INT_MIN NFCX_MRB_INT_MIN
#define MRB_SET_INSTANCE_TT(c, tt) ((void)0)
#define MRB_MT_PRIVATE (1u << 25)
#define MRB_MT_ENTRY(fn, key, flags) { (fn), (key), (uint32_t)(flags) },
#define MRB_MT_INIT_ROM(m, c, entries) nfcx_c_mt_init_rom((m), (c), (entries), sizeof(entries) / sizeof((entries)[0]))
#define E_STANDARD_ERROR mrb_class_get(mrb, "StandardError")
#define E_RUNTIME_ERROR mrb_class_get(mrb, "RuntimeError")
#define E_ARGUMENT_ERROR mrb_class_get(mrb, "ArgumentError")
#define E_TYPE_ERROR mrb_class_get(mrb, "TypeError")

#endif

#ifdef __cplusplus
extern "C" {
#define NFCX_C_NORETURN [[noreturn]]
#else
#define NFCX_C_NORETURN _Noreturn
#endif
typedef struct RString RString;
mrb_value nfcx_c_nil_value(void);
mrb_value nfcx_c_true_value(void);
mrb_value nfcx_c_false_value(void);
int nfcx_c_nil_p(mrb_value);
int nfcx_c_type(mrb_value);
int nfcx_c_string_p(mrb_value);
mrb_value nfcx_c_fixnum_value(mrb_int);
mrb_int nfcx_c_fixnum(mrb_value);
mrb_value nfcx_c_int_value(mrb_state *, mrb_int);
mrb_value nfcx_c_float_value(mrb_state *, double);
double nfcx_c_as_float(mrb_state *, mrb_value);
void *nfcx_c_malloc(mrb_state *, size_t);
void nfcx_c_free(mrb_state *, void *);
RClass *nfcx_c_class_get(mrb_state *, const char *);
int nfcx_c_class_defined(mrb_state *, const char *);
RClass *nfcx_c_define_class(mrb_state *, const char *, RClass *);
RClass *nfcx_c_define_class_under(mrb_state *, RClass *, const char *, RClass *);
RClass *nfcx_c_define_module(mrb_state *, const char *);
RClass *nfcx_c_define_module_under(mrb_state *, RClass *, const char *);
void nfcx_c_define_const(mrb_state *, RClass *, const char *, mrb_value);
void nfcx_c_define_method(mrb_state *, RClass *, const char *, mrb_func_t, mrb_aspec);
void nfcx_c_define_class_method(mrb_state *, RClass *, const char *, mrb_func_t, mrb_aspec);
void nfcx_c_define_module_function(mrb_state *, RClass *, const char *, mrb_func_t, mrb_aspec);
void nfcx_c_define_alias(mrb_state *, RClass *, const char *, const char *);
void nfcx_c_mt_init_rom(mrb_state *, RClass *, const mrb_mt_entry *, size_t);
mrb_value nfcx_c_class_value(RClass *);
mrb_value nfcx_c_object_value(RObject *);
mrb_value nfcx_c_basic_value(RBasic *);
mrb_sym nfcx_c_intern_cstr(mrb_state *, const char *);
mrb_value nfcx_c_iv_get(mrb_state *, mrb_value, mrb_sym);
void nfcx_c_iv_set(mrb_state *, mrb_value, mrb_sym, mrb_value);
void *nfcx_c_data_ptr(mrb_value);
void *nfcx_c_data_get_ptr(mrb_state *, mrb_value, const mrb_data_type *);
void *nfcx_c_data_check_get_ptr(mrb_state *, mrb_value, const mrb_data_type *);
void nfcx_c_data_init(mrb_value, void *, const mrb_data_type *);
mrb_int nfcx_c_get_args(mrb_state *, const char *, ...);
mrb_value nfcx_c_get_arg1(mrb_state *);
mrb_value nfcx_c_funcall(mrb_state *, mrb_value, const char *, mrb_int, ...);
NFCX_C_NORETURN void nfcx_c_raise(mrb_state *, RClass *, const char *);
NFCX_C_NORETURN void nfcx_c_raisef(mrb_state *, RClass *, const char *, ...);
mrb_value nfcx_c_str_new(mrb_state *, const char *, mrb_int);
mrb_value nfcx_c_str_new_cstr(mrb_state *, const char *);
mrb_value nfcx_c_str_new_static(mrb_state *, const char *, size_t);
char *nfcx_c_string_ptr(mrb_value);
mrb_int nfcx_c_string_len(mrb_value);
RString *nfcx_c_str_ptr(mrb_value);
int nfcx_c_str_frozen(RString *);
void nfcx_c_str_modify(mrb_state *, RString *);
void nfcx_c_str_resize(mrb_state *, mrb_value, mrb_int);
mrb_value nfcx_c_str_append(mrb_state *, mrb_value, mrb_value);
mrb_value nfcx_c_str_byte_subseq(mrb_state *, mrb_value, mrb_int, mrb_int);
mrb_value nfcx_c_obj_as_string(mrb_state *, mrb_value);
mrb_value nfcx_c_string_type(mrb_state *, mrb_value);
mrb_value nfcx_c_check_string_type(mrb_state *, mrb_value);
mrb_value nfcx_c_convert_type(mrb_state *, mrb_value, int, const char *, const char *);
const char *nfcx_c_sym_name(mrb_sym);
mrb_value nfcx_c_type_convert(mrb_state *, mrb_value, int, mrb_sym);

#ifdef __cplusplus
}
#else
#define mrb_nil_value nfcx_c_nil_value
#define mrb_true_value nfcx_c_true_value
#define mrb_false_value nfcx_c_false_value
#define mrb_nil_p nfcx_c_nil_p
#define mrb_type nfcx_c_type
#define mrb_string_p nfcx_c_string_p
#define mrb_fixnum_value nfcx_c_fixnum_value
#define mrb_fixnum nfcx_c_fixnum
#define mrb_int_value nfcx_c_int_value
#define mrb_float_value nfcx_c_float_value
#define mrb_as_float nfcx_c_as_float
#define mrb_malloc nfcx_c_malloc
#define mrb_free nfcx_c_free
#define mrb_class_get nfcx_c_class_get
#define mrb_class_defined nfcx_c_class_defined
#define mrb_define_class nfcx_c_define_class
#define mrb_define_class_under nfcx_c_define_class_under
#define mrb_define_module nfcx_c_define_module
#define mrb_define_module_under nfcx_c_define_module_under
#define mrb_define_const nfcx_c_define_const
#define mrb_define_method nfcx_c_define_method
#define mrb_define_class_method nfcx_c_define_class_method
#define mrb_define_module_function nfcx_c_define_module_function
#define mrb_define_alias nfcx_c_define_alias
#define mrb_obj_value(p) _Generic((p), RClass *: nfcx_c_class_value, RObject *: nfcx_c_object_value, RBasic *: nfcx_c_basic_value)(p)
#define mrb_intern_lit(m, s) nfcx_c_intern_cstr((m), (s))
#define mrb_iv_get nfcx_c_iv_get
#define mrb_iv_set nfcx_c_iv_set
#define DATA_PTR(v) nfcx_c_data_ptr(v)
#define mrb_data_get_ptr nfcx_c_data_get_ptr
#define mrb_data_check_get_ptr nfcx_c_data_check_get_ptr
#define mrb_data_init nfcx_c_data_init
#define mrb_get_args nfcx_c_get_args
#define mrb_get_arg1 nfcx_c_get_arg1
#define mrb_funcall nfcx_c_funcall
#define mrb_raise nfcx_c_raise
#define mrb_raisef nfcx_c_raisef
#define mrb_str_new nfcx_c_str_new
#define mrb_str_new_cstr nfcx_c_str_new_cstr
#define mrb_str_new_static nfcx_c_str_new_static
#define mrb_str_new_lit(m, s) mrb_str_new((m), (s), sizeof(s) - 1)
#define RSTRING_PTR nfcx_c_string_ptr
#define RSTRING_LEN nfcx_c_string_len
#define mrb_str_ptr nfcx_c_str_ptr
#define mrb_frozen_p nfcx_c_str_frozen
#define mrb_str_modify nfcx_c_str_modify
#define mrb_str_resize nfcx_c_str_resize
#define mrb_str_append nfcx_c_str_append
#define mrb_str_byte_subseq nfcx_c_str_byte_subseq
#define mrb_obj_as_string nfcx_c_obj_as_string
#define mrb_string_type nfcx_c_string_type
#define mrb_check_string_type nfcx_c_check_string_type
#define mrb_convert_type nfcx_c_convert_type
/* mruby 3's by-symbol forms, over the by-name ones */
#define mrb_class_get_id(m, s) nfcx_c_class_get((m), nfcx_c_sym_name(s))
#define mrb_class_defined_id(m, s) nfcx_c_class_defined((m), nfcx_c_sym_name(s))
#define mrb_define_class_id(m, s, super) nfcx_c_define_class((m), nfcx_c_sym_name(s), (super))
#define mrb_define_class_under_id(m, outer, s, super) nfcx_c_define_class_under((m), (outer), nfcx_c_sym_name(s), (super))
#define mrb_define_module_id(m, s) nfcx_c_define_module((m), nfcx_c_sym_name(s))
#define mrb_define_module_under_id(m, outer, s) nfcx_c_define_module_under((m), (outer), nfcx_c_sym_name(s))
#define mrb_define_const_id(m, c, s, v) nfcx_c_define_const((m), (c), nfcx_c_sym_name(s), (v))
#define mrb_funcall_id(m, recv, s, ...) nfcx_c_funcall((m), (recv), nfcx_c_sym_name(s), __VA_ARGS__)
#define mrb_type_convert nfcx_c_type_convert
#endif
#endif
