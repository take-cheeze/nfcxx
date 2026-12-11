/* CRuby's C API over the mrbbc runtime (mrbrt): a CRuby C extension compiles unmodified against these headers and runs its
 * methods in a lowered program (README.md next to this directory).
 *
 * A VALUE is the runtime's value word (MRBBC_VALUE 8, the default layout, only): small integers are (i << 1) | 1 as in
 * CRuby, false, nil and true are CRuby's words 0, 4 and 0x14, a symbol is (index << 2) | 2, and any other value is the
 * address of a runtime object. Floats are objects (there are no flonums). The words of the special constants are CRuby's,
 * so code that tests `if (v)` or zero-fills VALUEs reads false as CRuby's does.
 *
 * What is not here raises NotImplementedError at run time or fails to compile; nothing is silently approximated. */
#ifndef NFCX_CRUBY_RUBY_H
#define NFCX_CRUBY_RUBY_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdbool.h>
#include <inttypes.h>
#include <alloca.h>
#include <stdio.h>
#include <time.h>

/* the K&R-style prototypes some extensions still write (CRuby's ruby/st.h defines it the same way) */
#ifndef _
# define _(args) args
#endif

#ifndef MRBBC_VALUE
#define MRBBC_VALUE 8
#endif
#if MRBBC_VALUE != 8
#error "the CRuby API needs the 8-byte value layout (MRBBC_VALUE 8): a VALUE is a pointer-sized word"
#endif
#if UINTPTR_MAX != UINT64_MAX
#error "the CRuby API needs a 64-bit host"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define RUBY_API_VERSION_MAJOR 3
#define RUBY_API_VERSION_MINOR 4
#define RUBY_API_VERSION_TEENY 0
#define RUBY_API_VERSION_CODE (RUBY_API_VERSION_MAJOR * 10000 + RUBY_API_VERSION_MINOR * 100 + RUBY_API_VERSION_TEENY)
#define HAVE_RB_DEFINE_ALLOC_FUNC 1

typedef uintptr_t VALUE;
typedef intptr_t SIGNED_VALUE;
/* st.h's hash types (CRuby's ruby/ruby.h reaches them): a hash value and a table's data word, as on LP64 */
typedef uintptr_t st_index_t;
typedef uintptr_t st_data_t;
#define ST2FIX(h) LONG2FIX((long)(h))
/* an ID is the runtime's symbol index plus 1: 0 is no ID, as code that keeps `static ID id;` until its first use expects */
typedef uintptr_t ID;
#define SIZEOF_VALUE 8
#define SIZEOF_LONG 8
#define SIZEOF_INT 4
#define SIZEOF_VOIDP 8

#define RUBY_Qfalse ((VALUE)0x00)
#define RUBY_Qnil ((VALUE)0x04)
#define RUBY_Qtrue ((VALUE)0x14)
#define RUBY_Qundef ((VALUE)0x24)
#define Qfalse RUBY_Qfalse
#define Qnil RUBY_Qnil
#define Qtrue RUBY_Qtrue
#define Qundef RUBY_Qundef

#define RB_TEST(v) (((VALUE)(v) & ~Qnil) != 0)
#define RTEST(v) RB_TEST(v)
#define RB_NIL_P(v) ((VALUE)(v) == Qnil)
#define NIL_P(v) RB_NIL_P(v)
#define RB_UNDEF_P(v) ((VALUE)(v) == Qundef)
#define UNDEF_P(v) RB_UNDEF_P(v)
#define RB_NIL_OR_UNDEF_P(v) (NIL_P(v) || UNDEF_P(v))
#define RB_FIXNUM_P(v) (((VALUE)(v) & 1) != 0)
#define FIXNUM_P(v) RB_FIXNUM_P(v)
#define RB_STATIC_SYM_P(v) (((VALUE)(v) & 3) == 2)
#define STATIC_SYM_P(v) RB_STATIC_SYM_P(v)
#define RB_SPECIAL_CONST_P(v) ((((VALUE)(v) & 3) != 0) || (VALUE)(v) <= Qtrue)
#define SPECIAL_CONST_P(v) RB_SPECIAL_CONST_P(v)
#define rb_special_const_p(v) (SPECIAL_CONST_P(v) ? Qtrue : Qfalse)
#define RB_IMMEDIATE_P(v) SPECIAL_CONST_P(v)
#define IMMEDIATE_P(v) RB_IMMEDIATE_P(v)
#define FLONUM_P(v) 0
#define RB_FLONUM_P(v) 0

#define RUBY_FIXNUM_MAX (LONG_MAX >> 1)
#define RUBY_FIXNUM_MIN (LONG_MIN >> 1)
#define FIXNUM_MAX RUBY_FIXNUM_MAX
#define FIXNUM_MIN RUBY_FIXNUM_MIN
#define RB_POSFIXABLE(f) ((f) < FIXNUM_MAX + 1)
#define RB_NEGFIXABLE(f) ((f) >= FIXNUM_MIN)
#define RB_FIXABLE(f) (RB_POSFIXABLE(f) && RB_NEGFIXABLE(f))
#define POSFIXABLE(f) RB_POSFIXABLE(f)
#define NEGFIXABLE(f) RB_NEGFIXABLE(f)
#define FIXABLE(f) RB_FIXABLE(f)
#define RB_INT2FIX(i) ((VALUE)(((SIGNED_VALUE)(i)) * 2 + 1))
#define INT2FIX(i) RB_INT2FIX(i)
#define LONG2FIX(i) RB_INT2FIX(i)
#define RB_FIX2LONG(v) ((long)(((SIGNED_VALUE)(v)) >> 1))
#define FIX2LONG(v) RB_FIX2LONG(v)
#define FIX2ULONG(v) ((unsigned long)FIX2LONG(v))
#define FIX2INT(v) rb_fix2int(v)
#define FIX2UINT(v) ((unsigned int)rb_fix2int(v))
#define FIX2SHORT(v) ((short)rb_fix2int(v))

/* the type tags of rb_type (CRuby's values) */
enum ruby_value_type {
  RUBY_T_NONE = 0x00, RUBY_T_OBJECT = 0x01, RUBY_T_CLASS = 0x02, RUBY_T_MODULE = 0x03, RUBY_T_FLOAT = 0x04,
  RUBY_T_STRING = 0x05, RUBY_T_REGEXP = 0x06, RUBY_T_ARRAY = 0x07, RUBY_T_HASH = 0x08, RUBY_T_STRUCT = 0x09,
  RUBY_T_BIGNUM = 0x0a, RUBY_T_FILE = 0x0b, RUBY_T_DATA = 0x0c, RUBY_T_MATCH = 0x0d, RUBY_T_COMPLEX = 0x0e,
  RUBY_T_RATIONAL = 0x0f, RUBY_T_NIL = 0x11, RUBY_T_TRUE = 0x12, RUBY_T_FALSE = 0x13, RUBY_T_SYMBOL = 0x14,
  RUBY_T_FIXNUM = 0x15, RUBY_T_UNDEF = 0x16, RUBY_T_IMEMO = 0x1a, RUBY_T_NODE = 0x1b, RUBY_T_ICLASS = 0x1c,
  RUBY_T_ZOMBIE = 0x1d, RUBY_T_MOVED = 0x1e, RUBY_T_MASK = 0x1f
};
#define T_NONE RUBY_T_NONE
#define T_OBJECT RUBY_T_OBJECT
#define T_CLASS RUBY_T_CLASS
#define T_MODULE RUBY_T_MODULE
#define T_FLOAT RUBY_T_FLOAT
#define T_STRING RUBY_T_STRING
#define T_REGEXP RUBY_T_REGEXP
#define T_ARRAY RUBY_T_ARRAY
#define T_HASH RUBY_T_HASH
#define T_STRUCT RUBY_T_STRUCT
#define T_BIGNUM RUBY_T_BIGNUM
#define T_FILE RUBY_T_FILE
#define T_DATA RUBY_T_DATA
#define T_MATCH RUBY_T_MATCH
#define T_COMPLEX RUBY_T_COMPLEX
#define T_RATIONAL RUBY_T_RATIONAL
#define T_NIL RUBY_T_NIL
#define T_TRUE RUBY_T_TRUE
#define T_FALSE RUBY_T_FALSE
#define T_SYMBOL RUBY_T_SYMBOL
#define T_FIXNUM RUBY_T_FIXNUM
#define T_UNDEF RUBY_T_UNDEF
#define T_MASK RUBY_T_MASK

int rb_type(VALUE v);
#define RB_TYPE(v) rb_type(v)
#define TYPE(v) rb_type(v)
#define BUILTIN_TYPE(v) rb_type(v)
#define RB_BUILTIN_TYPE(v) rb_type(v)
#define RB_TYPE_P(v, t) (rb_type(v) == (int)(t))
#define rb_type_p(v, t) RB_TYPE_P(v, t)
#define RB_FLOAT_TYPE_P(v) RB_TYPE_P(v, T_FLOAT)
#define RB_SYMBOL_P(v) RB_TYPE_P(v, T_SYMBOL)
#define SYMBOL_P(v) RB_SYMBOL_P(v)
#define RB_DYNAMIC_SYM_P(v) 0
#define DYNAMIC_SYM_P(v) 0
#define RB_INTEGER_TYPE_P(v) (FIXNUM_P(v) || RB_TYPE_P(v, T_BIGNUM))
#define RB_BIGNUM_TYPE_P(v) RB_TYPE_P(v, T_BIGNUM)
#define RB_FLOAT_TYPE_P(v) RB_TYPE_P(v, T_FLOAT)
void rb_check_type(VALUE v, int t);
#define Check_Type(v, t) rb_check_type((VALUE)(v), (t))

/* ---- memory ---- */
void *ruby_xmalloc(size_t n);
void *ruby_xmalloc2(size_t n, size_t size);
void *ruby_xcalloc(size_t n, size_t size);
void *ruby_xrealloc(void *p, size_t n);
void *ruby_xrealloc2(void *p, size_t n, size_t size);
void ruby_xfree(void *p);
void ruby_malloc_size_overflow(size_t count, size_t elsize) __attribute__((noreturn));
#define xmalloc ruby_xmalloc
#define xmalloc2 ruby_xmalloc2
#define xcalloc ruby_xcalloc
#define xrealloc ruby_xrealloc
#define xrealloc2 ruby_xrealloc2
#define xfree ruby_xfree
#define RB_ALLOC_N(type, n) ((type *)ruby_xmalloc2((n), sizeof(type)))
#define RB_ALLOC(type) ((type *)ruby_xmalloc(sizeof(type)))
#define RB_ZALLOC_N(type, n) ((type *)ruby_xcalloc((n), sizeof(type)))
#define RB_ZALLOC(type) (RB_ZALLOC_N(type, 1))
#define RB_REALLOC_N(var, type, n) ((var) = (type *)ruby_xrealloc2((void *)(var), (n), sizeof(type)))
#define ALLOC_N RB_ALLOC_N
#define ALLOC RB_ALLOC
#define ZALLOC_N RB_ZALLOC_N
#define ZALLOC RB_ZALLOC
#define REALLOC_N RB_REALLOC_N
#define ALLOCA_N(type, n) ((type *)alloca(sizeof(type) * (n)))
/* ALLOCV: a heap buffer here (CRuby's may be on the stack); the VALUE that owns it is a String holding the bytes */
void *rb_alloc_tmp_buffer(volatile VALUE *store, long len);
void *rb_alloc_tmp_buffer_with_count(volatile VALUE *store, size_t len, size_t count);
void rb_free_tmp_buffer(volatile VALUE *store);
#define RB_ALLOCV(v, n) rb_alloc_tmp_buffer(&(v), (long)(n))
#define RB_ALLOCV_N(type, v, n) ((type *)rb_alloc_tmp_buffer_with_count(&(v), sizeof(type) * (size_t)(n), (size_t)(n)))
#define RB_ALLOCV_END(v) rb_free_tmp_buffer(&(v))
#define ALLOCV RB_ALLOCV
#define ALLOCV_N RB_ALLOCV_N
#define ALLOCV_END RB_ALLOCV_END
#define MEMZERO(p, type, n) memset((p), 0, sizeof(type) * (size_t)(n))
#define MEMCPY(p1, p2, type, n) memcpy((p1), (p2), sizeof(type) * (size_t)(n))
#define MEMMOVE(p1, p2, type, n) memmove((p1), (p2), sizeof(type) * (size_t)(n))
#define MEMCMP(p1, p2, type, n) memcmp((p1), (p2), sizeof(type) * (size_t)(n))
#define RUBY_ALIGNOF(type) _Alignof(type)

/* ---- the collector ---- */
void rb_gc_register_address(VALUE *addr);
void rb_gc_unregister_address(VALUE *addr);
void rb_global_variable(VALUE *addr);
void rb_gc_register_mark_object(VALUE v);
void rb_gc_mark(VALUE v);
void rb_gc_mark_movable(VALUE v);
void rb_gc_mark_maybe(VALUE v);
void rb_gc_mark_locations(const VALUE *start, const VALUE *end);
VALUE rb_gc_location(VALUE v);
void rb_deprecate_constant(VALUE mod, const char *name);
void rb_gc(void);
VALUE rb_gc_start(void);
VALUE rb_gc_enable(void);
VALUE rb_gc_disable(void);
void rb_gc_writebarrier(VALUE a, VALUE b);
void rb_gc_writebarrier_unprotect(VALUE v);
#define RB_OBJ_WRITE(a, slot, b) (*(slot) = (b), (VALUE)(*(slot)))
#define RB_OBJ_WRITTEN(a, oldv, b) ((void)(a), (void)(oldv), (void)(b))
#define RB_GC_GUARD(v) (*(volatile VALUE *)&(v))

/* ---- symbols and IDs ---- */
ID rb_intern(const char *name);
ID rb_intern2(const char *name, long len);
ID rb_intern3(const char *name, long len, void *enc);
ID rb_intern_str(VALUE str);
#define rb_intern_const(name) rb_intern(name)
#define CONST_ID(var, str) do { static ID cx_id_##var; if (!cx_id_##var) cx_id_##var = rb_intern(str); (var) = cx_id_##var; } while (0)
const char *rb_id2name(ID id);
VALUE rb_id2str(ID id);
VALUE rb_id2sym(ID id);
ID rb_sym2id(VALUE sym);
VALUE rb_sym2str(VALUE sym);
VALUE rb_to_symbol(VALUE name);
ID rb_to_id(VALUE name);
ID rb_check_id(volatile VALUE *namep);
VALUE rb_check_symbol(volatile VALUE *namep);
#define RB_ID2SYM(id) rb_id2sym(id)
#define RB_SYM2ID(v) rb_sym2id(v)
#define ID2SYM(id) rb_id2sym(id)
#define SYM2ID(v) rb_sym2id(v)
#define rb_intern_lit(s) rb_intern(s)
VALUE rb_sym_to_s(VALUE sym);
VALUE rb_str_intern(VALUE str);
int rb_is_const_id(ID id);
int rb_is_instance_id(ID id);

/* ---- numbers ---- */
VALUE rb_int2inum(intptr_t n);
VALUE rb_uint2inum(uintptr_t n);
VALUE rb_ll2inum(long long n);
VALUE rb_ull2inum(unsigned long long n);
long rb_num2long(VALUE v);
unsigned long rb_num2ulong(VALUE v);
long long rb_num2ll(VALUE v);
unsigned long long rb_num2ull(VALUE v);
long rb_num2int(VALUE v);
unsigned long rb_num2uint(VALUE v);
short rb_num2short(VALUE v);
unsigned short rb_num2ushort(VALUE v);
long rb_fix2int(VALUE v);
double rb_num2dbl(VALUE v);
VALUE rb_float_new(double d);
VALUE rb_float_new_in_heap(double d);
double rb_float_value(VALUE v);
VALUE rb_to_int(VALUE v);
VALUE rb_check_to_int(VALUE v);
VALUE rb_to_float(VALUE v);
VALUE rb_Integer(VALUE v);
VALUE rb_Float(VALUE v);
VALUE rb_int_positive_pow(long x, unsigned long y);
VALUE rb_num_coerce_bin(VALUE x, VALUE y, ID op);
VALUE rb_num_coerce_cmp(VALUE x, VALUE y, ID op);
VALUE rb_str_format(int argc, const VALUE *argv, VALUE fmt);
VALUE rb_marshal_load(VALUE port);
int rb_cmpint(VALUE val, VALUE a, VALUE b);
st_index_t rb_memhash(const void *ptr, long len);
void rb_copy_generic_ivar(VALUE clone, VALUE obj);
/* Rational: the runtime has none, so these raise NotImplementedError (mrbrt_gem_time.c and mrbrt_gem_complex.c say the same) */
VALUE rb_rational_new(VALUE num, VALUE den);
VALUE rb_rational_raw(VALUE num, VALUE den);
VALUE rb_Rational(VALUE num, VALUE den);
VALUE rb_rational_num(VALUE rat);
VALUE rb_rational_den(VALUE rat);
#define rb_rational_new1(x) rb_rational_new((x), INT2FIX(1))
#define rb_rational_new2(x, y) rb_rational_new((x), (y))
VALUE rb_cstr2inum(const char *s, int base);
VALUE rb_str2inum(VALUE s, int base);
VALUE rb_cstr_to_inum(const char *s, int base, int badcheck);
double rb_cstr_to_dbl(const char *s, int badcheck);
VALUE rb_dbl2big(double d);
VALUE rb_big2str(VALUE x, int base);
long rb_big2long(VALUE x);
unsigned long rb_big2ulong(VALUE x);
double rb_big2dbl(VALUE x);
long long rb_big2ll(VALUE x);
unsigned long long rb_big2ull(VALUE x);
int rb_big_sign(VALUE x);
#define RBIGNUM_SIGN(b) rb_big_sign(b)
#define RBIGNUM_POSITIVE_P(b) (rb_big_sign(b) != 0)
#define RBIGNUM_NEGATIVE_P(b) (rb_big_sign(b) == 0)
#define BIGNUM_SIGN(b) rb_big_sign(b)
size_t rb_absint_size(VALUE val, int *nlz_bits_ret);
int rb_absint_singlebit_p(VALUE val);
VALUE rb_big_cmp(VALUE x, VALUE y);
VALUE rb_big_plus(VALUE x, VALUE y);
VALUE rb_big_minus(VALUE x, VALUE y);
VALUE rb_big_mul(VALUE x, VALUE y);
VALUE rb_big_eq(VALUE x, VALUE y);
VALUE rb_int_plus(VALUE x, VALUE y);
VALUE rb_int_minus(VALUE x, VALUE y);
VALUE rb_int_mul(VALUE x, VALUE y);
VALUE rb_int_lshift(VALUE x, VALUE y);
VALUE rb_int_cmp(VALUE x, VALUE y);
VALUE rb_int_equal(VALUE x, VALUE y);
VALUE rb_int_idiv(VALUE x, VALUE y);
VALUE rb_int_modulo(VALUE x, VALUE y);
VALUE rb_int_and(VALUE x, VALUE y);
VALUE rb_int_positive_p(VALUE x);
#define INT2NUM(i) rb_int2inum((intptr_t)(i))
#define UINT2NUM(i) rb_uint2inum((uintptr_t)(i))
#define LONG2NUM(i) rb_int2inum((intptr_t)(i))
#define ULONG2NUM(i) rb_uint2inum((uintptr_t)(i))
#define LL2NUM(i) rb_ll2inum((long long)(i))
#define ULL2NUM(i) rb_ull2inum((unsigned long long)(i))
#define SIZET2NUM(i) rb_uint2inum((uintptr_t)(i))
#define SSIZET2NUM(i) rb_int2inum((intptr_t)(i))
#define OFFT2NUM(i) rb_ll2inum((long long)(i))
#define CHR2FIX(c) INT2FIX((long)((c) & 0xff))
#define RB_INT2NUM INT2NUM
#define RB_LONG2NUM LONG2NUM
#define NUM2LONG(v) rb_num2long(v)
#define NUM2ULONG(v) rb_num2ulong(v)
#define NUM2LL(v) rb_num2ll(v)
#define NUM2ULL(v) rb_num2ull(v)
#define NUM2INT(v) ((int)rb_num2int(v))
#define NUM2UINT(v) ((unsigned int)rb_num2uint(v))
#define NUM2SHORT(v) rb_num2short(v)
#define NUM2USHORT(v) rb_num2ushort(v)
#define NUM2SIZET(v) ((size_t)rb_num2ulong(v))
#define NUM2SSIZET(v) ((ssize_t)rb_num2long(v))
#define NUM2OFFT(v) ((off_t)rb_num2ll(v))
#define NUM2DBL(v) rb_num2dbl(v)
#define NUM2CHR(v) rb_num2chr(v)
char rb_num2chr(VALUE v);
#define RB_NUM2LONG NUM2LONG
#define RB_NUM2INT NUM2INT
#define DBL2NUM(d) rb_float_new(d)
#define RFLOAT_VALUE(v) rb_float_value(v)
#define RB_FLOAT_VALUE(v) rb_float_value(v)

/* ---- classes, modules, constants and methods ---- */
extern VALUE rb_cObject, rb_cBasicObject, rb_cModule, rb_cClass, rb_cString, rb_cArray, rb_cHash, rb_cInteger,
    rb_cFloat, rb_cNumeric, rb_cSymbol, rb_cNilClass, rb_cTrueClass, rb_cFalseClass, rb_cProc, rb_cRange, rb_cRegexp,
    rb_cMatch, rb_cTime, rb_cIO, rb_cFile, rb_cStruct, rb_cComplex, rb_cRational, rb_cEncoding, rb_cMethod, rb_cRandom,
    rb_cThread, rb_cData;
extern VALUE rb_mKernel, rb_mComparable, rb_mEnumerable, rb_mMath, rb_mProcess, rb_mErrno, rb_mGC;
extern VALUE rb_eException, rb_eStandardError, rb_eRuntimeError, rb_eArgError, rb_eTypeError, rb_eNameError,
    rb_eNoMethodError, rb_eIndexError, rb_eKeyError, rb_eRangeError, rb_eIOError, rb_eEOFError, rb_eNotImpError,
    rb_eNoMemError, rb_eFrozenError, rb_eZeroDivError, rb_eFloatDomainError, rb_eEncodingError, rb_eEncCompatError,
    rb_eStopIteration, rb_eScriptError, rb_eSyntaxError, rb_eLoadError, rb_eSystemCallError, rb_eLocalJumpError,
    rb_eSecurityError, rb_eInterrupt, rb_eSignal, rb_eFatal, rb_eSystemExit, rb_eRegexpError, rb_eThreadError,
    rb_eMathDomainError, rb_eSysStackError;

VALUE rb_define_class(const char *name, VALUE super);
VALUE rb_define_class_under(VALUE outer, const char *name, VALUE super);
VALUE rb_define_class_id_under(VALUE outer, ID id, VALUE super);
VALUE rb_define_module(const char *name);
VALUE rb_define_module_under(VALUE outer, const char *name);
VALUE rb_define_module_id_under(VALUE outer, ID id);
VALUE rb_class_new(VALUE super);
VALUE rb_module_new(void);
void rb_include_module(VALUE klass, VALUE module);
void rb_extend_object(VALUE obj, VALUE module);
void rb_prepend_module(VALUE klass, VALUE module);
typedef VALUE (*rb_alloc_func_t)(VALUE klass);
void rb_define_alloc_func(VALUE klass, rb_alloc_func_t func);
void rb_undef_alloc_func(VALUE klass);
rb_alloc_func_t rb_get_alloc_func(VALUE klass);

/* a method's C function, by its arity: 0..15 the arguments after self, -1 (argc, argv, self), -2 (self, args) */
typedef VALUE (*cx_anyargs)();
#define RUBY_METHOD_FUNC(f) ((VALUE (*)(void))(f))
void rb_define_method(VALUE klass, const char *name, VALUE (*func)(void), int argc);
void rb_define_private_method(VALUE klass, const char *name, VALUE (*func)(void), int argc);
void rb_define_protected_method(VALUE klass, const char *name, VALUE (*func)(void), int argc);
void rb_define_singleton_method(VALUE obj, const char *name, VALUE (*func)(void), int argc);
void rb_define_module_function(VALUE module, const char *name, VALUE (*func)(void), int argc);
void rb_define_global_function(const char *name, VALUE (*func)(void), int argc);
void rb_define_method_id(VALUE klass, ID mid, VALUE (*func)(void), int argc);
#define rb_define_method(k, n, f, a) rb_define_method((k), (n), (VALUE (*)(void))(f), (a))
#define rb_define_private_method(k, n, f, a) rb_define_private_method((k), (n), (VALUE (*)(void))(f), (a))
#define rb_define_protected_method(k, n, f, a) rb_define_protected_method((k), (n), (VALUE (*)(void))(f), (a))
#define rb_define_singleton_method(k, n, f, a) rb_define_singleton_method((k), (n), (VALUE (*)(void))(f), (a))
#define rb_define_module_function(k, n, f, a) rb_define_module_function((k), (n), (VALUE (*)(void))(f), (a))
#define rb_define_global_function(n, f, a) rb_define_global_function((n), (VALUE (*)(void))(f), (a))
#define rb_define_method_id(k, n, f, a) rb_define_method_id((k), (n), (VALUE (*)(void))(f), (a))
void rb_define_alias(VALUE klass, const char *name, const char *orig);
void rb_alias(VALUE klass, ID name, ID orig);
void rb_undef_method(VALUE klass, const char *name);
void rb_undef(VALUE klass, ID id);
void rb_define_attr(VALUE klass, const char *name, int read, int write);
void rb_attr(VALUE klass, ID id, int read, int write, int ex);
void rb_define_const(VALUE klass, const char *name, VALUE val);
void rb_define_global_const(const char *name, VALUE val);
void rb_const_set(VALUE klass, ID id, VALUE val);
VALUE rb_const_get(VALUE klass, ID id);
VALUE rb_const_get_at(VALUE klass, ID id);
VALUE rb_const_get_from(VALUE klass, ID id);
int rb_const_defined(VALUE klass, ID id);
int rb_const_defined_at(VALUE klass, ID id);
VALUE rb_path2class(const char *path);
VALUE rb_path_to_class(VALUE path);
void rb_define_variable(const char *name, VALUE *var);
VALUE rb_gv_get(const char *name);
VALUE rb_gv_set(const char *name, VALUE val);
VALUE rb_cvar_get(VALUE klass, ID id);
void rb_cvar_set(VALUE klass, ID id, VALUE val);
VALUE rb_cv_get(VALUE klass, const char *name);
void rb_cv_set(VALUE klass, const char *name, VALUE val);
int rb_cvar_defined(VALUE klass, ID id);

VALUE rb_obj_class(VALUE obj);
VALUE rb_class_of(VALUE obj);
#define CLASS_OF(v) rb_class_of((VALUE)(v))
#define RBASIC_CLASS(v) rb_class_of((VALUE)(v))
VALUE rb_class_real(VALUE klass);
VALUE rb_class_superclass(VALUE klass);
VALUE rb_singleton_class(VALUE obj);
VALUE rb_class_name(VALUE klass);
VALUE rb_class_path(VALUE klass);
VALUE rb_mod_name(VALUE mod);
const char *rb_class2name(VALUE klass);
const char *rb_obj_classname(VALUE obj);
VALUE rb_obj_is_kind_of(VALUE obj, VALUE klass);
VALUE rb_obj_is_instance_of(VALUE obj, VALUE klass);
VALUE rb_class_inherited_p(VALUE mod, VALUE arg);
int rb_respond_to(VALUE obj, ID id);
int rb_obj_respond_to(VALUE obj, ID id, int priv);
int rb_method_boundp(VALUE klass, ID id, int ex);

/* ---- objects ---- */
VALUE rb_obj_alloc(VALUE klass);
VALUE rb_class_new_instance(int argc, const VALUE *argv, VALUE klass);
VALUE rb_class_new_instance_kw(int argc, const VALUE *argv, VALUE klass, int kw_splat);
VALUE rb_obj_dup(VALUE obj);
VALUE rb_obj_clone(VALUE obj);
VALUE rb_obj_freeze(VALUE obj);
VALUE rb_obj_frozen_p(VALUE obj);
void rb_check_frozen(VALUE obj);
void rb_error_frozen_object(VALUE obj) __attribute__((noreturn));
#define rb_check_frozen_inline(o) rb_check_frozen(o)
#define OBJ_FROZEN(o) RTEST(rb_obj_frozen_p((VALUE)(o)))
#define OBJ_FROZEN_RAW(o) OBJ_FROZEN(o)
#define RB_OBJ_FROZEN_RAW(o) OBJ_FROZEN(o)
#define RB_OBJ_FROZEN(o) OBJ_FROZEN(o)
#define OBJ_FREEZE(o) ((void)rb_obj_freeze((VALUE)(o)))
#define RB_OBJ_FREEZE(o) OBJ_FREEZE(o)
#define OBJ_TAINT(o) ((void)(o))
#define OBJ_TAINTED(o) 0
#define OBJ_UNTRUST(o) ((void)(o))
#define OBJ_INFECT(a, b) ((void)(a), (void)(b))
VALUE rb_obj_hide(VALUE obj);
VALUE rb_obj_reveal(VALUE obj, VALUE klass);
VALUE rb_obj_id(VALUE obj);
VALUE rb_obj_as_string(VALUE obj);
VALUE rb_any_to_s(VALUE obj);
VALUE rb_inspect(VALUE obj);
VALUE rb_obj_instance_variables(VALUE obj);
int rb_equal(VALUE a, VALUE b);
int rb_eql(VALUE a, VALUE b);
VALUE rb_obj_equal(VALUE a, VALUE b);
VALUE rb_hash(VALUE obj);
VALUE rb_convert_type(VALUE v, int type, const char *tname, const char *method);
VALUE rb_check_convert_type(VALUE v, int type, const char *tname, const char *method);
VALUE rb_check_funcall(VALUE recv, ID mid, int argc, const VALUE *argv);

VALUE rb_iv_get(VALUE obj, const char *name);
VALUE rb_iv_set(VALUE obj, const char *name, VALUE val);
VALUE rb_ivar_get(VALUE obj, ID id);
VALUE rb_ivar_set(VALUE obj, ID id, VALUE val);
VALUE rb_ivar_defined(VALUE obj, ID id);
VALUE rb_attr_get(VALUE obj, ID id);

/* ---- calls and blocks ---- */
VALUE rb_funcall(VALUE recv, ID mid, int n, ...);
VALUE rb_funcallv(VALUE recv, ID mid, int argc, const VALUE *argv);
VALUE rb_funcallv_kw(VALUE recv, ID mid, int argc, const VALUE *argv, int kw_splat);
VALUE rb_funcallv_public(VALUE recv, ID mid, int argc, const VALUE *argv);
VALUE rb_funcall2(VALUE recv, ID mid, int argc, const VALUE *argv);
VALUE rb_funcall3(VALUE recv, ID mid, int argc, const VALUE *argv);
VALUE rb_funcall_passing_block(VALUE recv, ID mid, int argc, const VALUE *argv);
VALUE rb_funcall_with_block(VALUE recv, ID mid, int argc, const VALUE *argv, VALUE procval);
VALUE rb_call_super(int argc, const VALUE *argv);
VALUE rb_current_receiver(void);
int rb_block_given_p(void);
void rb_need_block(void);
VALUE rb_block_proc(void);
VALUE rb_block_lambda(void);
VALUE rb_yield(VALUE val);
VALUE rb_yield_values(int n, ...);
VALUE rb_yield_values2(int argc, const VALUE *argv);
VALUE rb_yield_splat(VALUE args);
VALUE rb_proc_call(VALUE proc, VALUE args);
VALUE rb_proc_call_with_block(VALUE proc, int argc, const VALUE *argv, VALUE passed);
VALUE rb_obj_is_proc(VALUE v);
VALUE rb_obj_is_method(VALUE v);
#define RB_BLOCK_CALL_FUNC_ARGLIST(yielded_arg, callback_arg) VALUE yielded_arg, VALUE callback_arg, int argc, const VALUE *argv, VALUE blockarg
typedef VALUE rb_block_call_func(RB_BLOCK_CALL_FUNC_ARGLIST(yielded_arg, callback_arg));
typedef rb_block_call_func *rb_block_call_func_t;
VALUE rb_block_call(VALUE obj, ID mid, int argc, const VALUE *argv, rb_block_call_func_t bl_proc, VALUE data2);
VALUE rb_block_call_kw(VALUE obj, ID mid, int argc, const VALUE *argv, rb_block_call_func_t bl_proc, VALUE data2, int kw_splat);
VALUE rb_iterate(VALUE (*it_proc)(VALUE), VALUE data1, rb_block_call_func_t bl_proc, VALUE data2);
VALUE rb_each(VALUE obj);
VALUE rb_proc_new(rb_block_call_func_t func, VALUE val);
VALUE rb_catch(const char *tag, rb_block_call_func_t func, VALUE data);
VALUE rb_catch_obj(VALUE tag, rb_block_call_func_t func, VALUE data);
void rb_throw(const char *tag, VALUE val) __attribute__((noreturn));
void rb_throw_obj(VALUE tag, VALUE val) __attribute__((noreturn));
void rb_iter_break(void) __attribute__((noreturn));
void rb_iter_break_value(VALUE val) __attribute__((noreturn));
VALUE rb_eval_string(const char *src);
VALUE rb_obj_instance_eval(int argc, const VALUE *argv, VALUE self);
VALUE rb_enumeratorize(VALUE obj, VALUE meth, int argc, const VALUE *argv);
#define RETURN_ENUMERATOR(obj, argc, argv) \
  do { if (!rb_block_given_p()) return rb_enumeratorize((obj), ID2SYM(rb_frame_this_func()), (argc), (argv)); } while (0)
#define RETURN_SIZED_ENUMERATOR(obj, argc, argv, size_fn) RETURN_ENUMERATOR(obj, argc, argv)
ID rb_frame_this_func(void);
ID rb_frame_callee(void);

/* ---- arguments ---- */
int rb_scan_args(int argc, const VALUE *argv, const char *fmt, ...);
int rb_scan_args_kw(int kw_splat, int argc, const VALUE *argv, const char *fmt, ...);
int rb_get_kwargs(VALUE keyword_hash, const ID *table, int required, int optional, VALUE *values);
VALUE rb_extract_keywords(VALUE *orighash);
void rb_error_arity(int argc, int min, int max) __attribute__((noreturn));
/* an expression, as CRuby's inline function: the count */
static inline int rb_check_arity(int argc, int min, int max) {
  if (argc < min || (max != -1 && argc > max)) rb_error_arity(argc, min, max);
  return argc;
}
#define UNLIMITED_ARGUMENTS (-1)
int rb_keyword_given_p(void);
#define RB_PASS_KEYWORDS 1
#define RB_NO_KEYWORDS 0
#define RB_PASS_CALLED_KEYWORDS rb_keyword_given_p()

/* ---- errors ---- */
#define PRI_VALUE_PREFIX "l"
#define RUBY_PRI_VALUE_MARK "\v"
#define PRIsVALUE PRI_VALUE_PREFIX "i" RUBY_PRI_VALUE_MARK
#define PRI_SIZE_PREFIX "z"
#define PRIdSIZE PRI_SIZE_PREFIX "d"
#define PRIuSIZE PRI_SIZE_PREFIX "u"
void rb_raise(VALUE klass, const char *fmt, ...) __attribute__((noreturn));
void rb_exc_raise(VALUE exc) __attribute__((noreturn));
void rb_fatal(const char *fmt, ...) __attribute__((noreturn));
void rb_bug(const char *fmt, ...) __attribute__((noreturn));
void rb_notimplement(void) __attribute__((noreturn));
void rb_sys_fail(const char *msg) __attribute__((noreturn));
void rb_sys_fail_str(VALUE msg) __attribute__((noreturn));
void rb_syserr_fail(int err, const char *msg) __attribute__((noreturn));
void rb_syserr_fail_str(int err, VALUE msg) __attribute__((noreturn));
void rb_mod_sys_fail(VALUE mod, const char *msg) __attribute__((noreturn));
void rb_memerror(void) __attribute__((noreturn));
void rb_invalid_str(const char *str, const char *type) __attribute__((noreturn));
void rb_frozen_error_raise(VALUE recv, const char *fmt, ...) __attribute__((noreturn));
void rb_name_error(ID id, const char *fmt, ...) __attribute__((noreturn));
void rb_warn(const char *fmt, ...);
void rb_warning(const char *fmt, ...);
VALUE rb_exc_new(VALUE klass, const char *ptr, long len);
VALUE rb_exc_new_cstr(VALUE klass, const char *s);
VALUE rb_exc_new_str(VALUE klass, VALUE str);
#define rb_exc_new2 rb_exc_new_cstr
#define rb_exc_new3 rb_exc_new_str
VALUE rb_errinfo(void);
void rb_set_errinfo(VALUE err);
VALUE rb_protect(VALUE (*func)(VALUE), VALUE arg, int *state);
void rb_jump_tag(int state) __attribute__((noreturn));
VALUE rb_rescue(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*r_proc)(VALUE, VALUE), VALUE data2);
VALUE rb_rescue2(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*r_proc)(VALUE, VALUE), VALUE data2, ...);
VALUE rb_ensure(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*e_proc)(VALUE), VALUE data2);
#define RUBY_TAG_RAISE 6
#define TAG_RAISE RUBY_TAG_RAISE
#define RUBY_TAG_THROW 7
#define TAG_THROW RUBY_TAG_THROW
#define rb_exc_fatal rb_exc_raise

/* ---- strings ---- */
struct cx_rstring_view { long len; char *ptr; };
char *rb_cx_str_ptr(VALUE str);
long rb_cx_str_len(VALUE str);
#define RSTRING_PTR(s) rb_cx_str_ptr((VALUE)(s))
#define RSTRING_LEN(s) rb_cx_str_len((VALUE)(s))
#define RSTRING_LENINT(s) ((int)RSTRING_LEN(s))
#define RSTRING_END(s) (RSTRING_PTR(s) + RSTRING_LEN(s))
#define RSTRING_GETMEM(s, ptrvar, lenvar) ((ptrvar) = RSTRING_PTR(s), (lenvar) = RSTRING_LEN(s))
#define RSTRING_EMBED_LEN_MAX 23
VALUE rb_str_new(const char *ptr, long len);
VALUE rb_str_new_cstr(const char *ptr);
VALUE rb_str_new_shared(VALUE str);
VALUE rb_str_new_frozen(VALUE str);
VALUE rb_str_new_with_class(VALUE obj, const char *ptr, long len);
VALUE rb_str_new_static(const char *ptr, long len);
VALUE rb_usascii_str_new(const char *ptr, long len);
VALUE rb_usascii_str_new_cstr(const char *ptr);
VALUE rb_usascii_str_new_static(const char *ptr, long len);
VALUE rb_utf8_str_new(const char *ptr, long len);
VALUE rb_utf8_str_new_cstr(const char *ptr);
VALUE rb_utf8_str_new_static(const char *ptr, long len);
VALUE rb_external_str_new(const char *ptr, long len);
VALUE rb_external_str_new_cstr(const char *ptr);
VALUE rb_locale_str_new(const char *ptr, long len);
VALUE rb_locale_str_new_cstr(const char *ptr);
VALUE rb_filesystem_str_new(const char *ptr, long len);
VALUE rb_filesystem_str_new_cstr(const char *ptr);
VALUE rb_str_buf_new(long capa);
VALUE rb_str_buf_new_cstr(const char *ptr);
VALUE rb_str_tmp_new(long len);
#define rb_str_new2 rb_str_new_cstr
#define rb_str_new3 rb_str_new_shared
#define rb_str_new4 rb_str_new_frozen
#define rb_str_new5 rb_str_new_with_class
#define rb_str_buf_new2 rb_str_buf_new_cstr
#define rb_usascii_str_new2 rb_usascii_str_new_cstr
#define rb_strlen_lit(str) (sizeof(str "") - 1)
#define rb_str_new_lit(str) rb_str_new_static((str), rb_strlen_lit(str))
#define rb_str_new_literal(str) rb_str_new_lit(str)
#define rb_usascii_str_new_lit(str) rb_usascii_str_new_static((str), rb_strlen_lit(str))
#define rb_utf8_str_new_lit(str) rb_utf8_str_new_static((str), rb_strlen_lit(str))
VALUE rb_str_cat(VALUE str, const char *ptr, long len);
VALUE rb_str_cat_cstr(VALUE str, const char *ptr);
#define rb_str_cat2 rb_str_cat_cstr
VALUE rb_str_buf_cat(VALUE str, const char *ptr, long len);
VALUE rb_str_buf_cat2(VALUE str, const char *ptr);
#define rb_str_buf_cat_ascii rb_str_cat_cstr
VALUE rb_str_buf_append(VALUE str, VALUE str2);
VALUE rb_str_append(VALUE str, VALUE str2);
VALUE rb_str_concat(VALUE str, VALUE obj);
VALUE rb_str_plus(VALUE a, VALUE b);
VALUE rb_str_times(VALUE str, VALUE times);
VALUE rb_str_dup(VALUE str);
VALUE rb_str_resurrect(VALUE str);
VALUE rb_str_resize(VALUE str, long len);
void rb_str_set_len(VALUE str, long len);
void rb_str_modify(VALUE str);
void rb_str_modify_expand(VALUE str, long expand);
size_t rb_str_capacity(VALUE str);
VALUE rb_str_freeze(VALUE str);
VALUE rb_str_dup_frozen(VALUE str);
VALUE rb_str_to_str(VALUE v);
VALUE rb_string_value(volatile VALUE *ptr);
char *rb_string_value_ptr(volatile VALUE *ptr);
char *rb_string_value_cstr(volatile VALUE *ptr);
#define StringValue(v) rb_string_value(&(v))
#define StringValuePtr(v) rb_string_value_ptr(&(v))
#define StringValueCStr(v) rb_string_value_cstr(&(v))
#define SafeStringValue(v) StringValue(v)
#define FilePathValue(v) StringValue(v)
VALUE rb_check_string_type(VALUE v);
VALUE rb_String(VALUE v);
VALUE rb_str_equal(VALUE a, VALUE b);
int rb_str_cmp(VALUE a, VALUE b);
VALUE rb_str_hash(VALUE str);
VALUE rb_str_inspect(VALUE str);
VALUE rb_str_dump(VALUE str);
VALUE rb_str_substr(VALUE str, long beg, long len);
VALUE rb_str_subseq(VALUE str, long beg, long len);
VALUE rb_str_split(VALUE str, const char *sep);
VALUE rb_str_length(VALUE str);
long rb_str_strlen(VALUE str);
VALUE rb_str_to_inum(VALUE str, int base, int badcheck);
double rb_str_to_dbl(VALUE str, int badcheck);
VALUE rb_str_format(int argc, const VALUE *argv, VALUE fmt);
VALUE rb_sprintf(const char *fmt, ...);
VALUE rb_vsprintf(const char *fmt, va_list ap);
VALUE rb_str_catf(VALUE str, const char *fmt, ...);
VALUE rb_str_vcatf(VALUE str, const char *fmt, va_list ap);
VALUE rb_f_sprintf(int argc, const VALUE *argv);
VALUE rb_str_ellipsize(VALUE str, long len);
VALUE rb_str_scrub(VALUE str, VALUE repl);
VALUE rb_str_succ(VALUE str);
VALUE rb_str_replace(VALUE str, VALUE str2);
VALUE rb_interned_str(const char *ptr, long len);
VALUE rb_interned_str_cstr(const char *ptr);
VALUE rb_str_to_interned_str(VALUE str);
VALUE rb_str_uminus(VALUE str);
VALUE rb_str_buf_cat_byte(VALUE str, unsigned char byte);
VALUE rb_str_drop_bytes(VALUE str, long len);
int rb_str_comparable(VALUE a, VALUE b);
char *ruby_strdup(const char *s);
int ruby_snprintf(char *buf, size_t n, const char *fmt, ...);
int ruby_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
VALUE rb_obj_freeze_inline(VALUE obj);

/* ---- arrays ---- */
VALUE rb_ary_new(void);
VALUE rb_ary_new_capa(long capa);
VALUE rb_ary_new_from_args(long n, ...);
VALUE rb_ary_new_from_values(long n, const VALUE *elts);
#define rb_ary_new2 rb_ary_new_capa
#define rb_ary_new3 rb_ary_new_from_args
#define rb_ary_new4 rb_ary_new_from_values
#define rb_assoc_new(a, b) rb_ary_new_from_args(2, (a), (b))
VALUE rb_ary_hidden_new(long capa);
VALUE rb_ary_push(VALUE ary, VALUE item);
VALUE rb_ary_pop(VALUE ary);
VALUE rb_ary_shift(VALUE ary);
VALUE rb_ary_unshift(VALUE ary, VALUE item);
VALUE rb_ary_entry(VALUE ary, long offset);
void rb_ary_store(VALUE ary, long idx, VALUE val);
VALUE rb_ary_aref1(VALUE ary, VALUE arg);
VALUE rb_ary_dup(VALUE ary);
VALUE rb_ary_clear(VALUE ary);
VALUE rb_ary_concat(VALUE x, VALUE y);
VALUE rb_ary_plus(VALUE x, VALUE y);
VALUE rb_ary_join(VALUE ary, VALUE sep);
VALUE rb_ary_reverse(VALUE ary);
VALUE rb_ary_includes(VALUE ary, VALUE item);
VALUE rb_ary_delete(VALUE ary, VALUE item);
VALUE rb_ary_delete_at(VALUE ary, long pos);
VALUE rb_ary_subseq(VALUE ary, long beg, long len);
VALUE rb_ary_to_ary(VALUE obj);
VALUE rb_ary_to_s(VALUE ary);
VALUE rb_ary_freeze(VALUE ary);
VALUE rb_ary_sort(VALUE ary);
VALUE rb_ary_sort_bang(VALUE ary);
VALUE rb_ary_resize(VALUE ary, long len);
VALUE rb_ary_cat(VALUE ary, const VALUE *train, long len);
VALUE rb_ary_assoc(VALUE ary, VALUE key);
VALUE rb_ary_last(int argc, const VALUE *argv, VALUE ary);
VALUE rb_check_array_type(VALUE v);
VALUE rb_Array(VALUE v);
VALUE rb_get_values_at(VALUE obj, long olen, int argc, const VALUE *argv, VALUE (*func)(VALUE, long));
long rb_cx_ary_len(VALUE ary);
VALUE *rb_cx_ary_ptr(VALUE ary);
#define RARRAY_LEN(a) rb_cx_ary_len((VALUE)(a))
#define RARRAY_LENINT(a) ((int)RARRAY_LEN(a))
#define RARRAY_PTR(a) rb_cx_ary_ptr((VALUE)(a))
#define RARRAY_CONST_PTR(a) ((const VALUE *)rb_cx_ary_ptr((VALUE)(a)))
#define RARRAY_CONST_PTR_TRANSIENT(a) RARRAY_CONST_PTR(a)
#define RARRAY_AREF(a, i) rb_ary_entry((VALUE)(a), (long)(i))
#define RARRAY_ASET(a, i, v) rb_ary_store((VALUE)(a), (long)(i), (v))
#define RARRAY_PTR_USE(a, ptr_name, expr) do { VALUE *ptr_name = rb_cx_ary_ptr(a); expr; } while (0)
#define RARRAY_PTR_USE_TRANSIENT RARRAY_PTR_USE
#define RARRAY_EMBED_LEN_MAX 3

/* ---- hashes ---- */
VALUE rb_hash_new(void);
VALUE rb_hash_new_capa(long capa);
VALUE rb_hash_aref(VALUE hash, VALUE key);
VALUE rb_hash_aset(VALUE hash, VALUE key, VALUE val);
VALUE rb_hash_lookup(VALUE hash, VALUE key);
VALUE rb_hash_lookup2(VALUE hash, VALUE key, VALUE def);
VALUE rb_hash_fetch(VALUE hash, VALUE key);
VALUE rb_hash_delete(VALUE hash, VALUE key);
VALUE rb_hash_delete_if(VALUE hash);
VALUE rb_hash_clear(VALUE hash);
VALUE rb_hash_keys(VALUE hash);
VALUE rb_hash_values(VALUE hash);
VALUE rb_hash_has_key(VALUE hash, VALUE key);
VALUE rb_hash_size(VALUE hash);
size_t rb_hash_size_num(VALUE hash);
VALUE rb_hash_dup(VALUE hash);
VALUE rb_hash_freeze(VALUE hash);
VALUE rb_hash_set_ifnone(VALUE hash, VALUE ifnone);
VALUE rb_hash_update_by(VALUE h1, VALUE h2, void *func);
void rb_hash_bulk_insert(long argc, const VALUE *argv, VALUE hash);
VALUE rb_check_hash_type(VALUE v);
VALUE rb_Hash(VALUE v);
VALUE rb_hash_start(VALUE h);
enum st_retval { ST_CONTINUE = 0, ST_STOP = 1, ST_DELETE = 2, ST_CHECK = 3, ST_REPLACE = 4 };
void rb_hash_foreach(VALUE hash, int (*func)(VALUE key, VALUE val, VALUE arg), VALUE arg);
#define rb_hash_foreach(h, f, a) rb_hash_foreach((h), (int (*)(VALUE, VALUE, VALUE))(f), (a))
#define RHASH_SIZE(h) rb_hash_size_num((VALUE)(h))
#define RHASH_EMPTY_P(h) (RHASH_SIZE(h) == 0)
#define RHASH_TBL(h) rb_cx_no_tbl(h)
#define RHASH_IFNONE(h) rb_cx_hash_ifnone(h)
VALUE rb_cx_hash_ifnone(VALUE h);
void *rb_cx_no_tbl(VALUE h) __attribute__((noreturn));

/* ---- ranges, structs, procs, time ---- */
VALUE rb_range_new(VALUE beg, VALUE end, int exclude_end);
int rb_range_values(VALUE range, VALUE *begp, VALUE *endp, int *exclp);
VALUE rb_range_beg_len(VALUE range, long *begp, long *lenp, long len, int err);
VALUE rb_struct_new(VALUE klass, ...);
VALUE rb_struct_define(const char *name, ...);
VALUE rb_struct_aref(VALUE s, VALUE idx);
VALUE rb_struct_aset(VALUE s, VALUE idx, VALUE val);
VALUE rb_struct_getmember(VALUE s, ID id);
VALUE rb_struct_define_under(VALUE outer, const char *name, ...);
VALUE rb_struct_alloc(VALUE klass, VALUE values);
VALUE rb_struct_members(VALUE s);
VALUE rb_struct_s_members(VALUE klass);
VALUE rb_struct_size(VALUE s);
#define RSTRUCT_LEN(s) NUM2LONG(rb_struct_size(s))
#define RSTRUCT_GET(s, i) rb_struct_aref((s), LONG2NUM(i))
#define RSTRUCT_SET(s, i, v) rb_struct_aset((s), LONG2NUM(i), (v))
VALUE rb_time_new(time_t sec, long usec);
VALUE rb_time_nano_new(time_t sec, long nsec);
VALUE rb_time_num_new(VALUE timev, VALUE off);
struct timeval rb_time_interval(VALUE num);
struct timeval rb_time_timeval(VALUE time);
struct timespec rb_time_timespec(VALUE time);

/* ---- data objects ---- */
typedef void (*RUBY_DATA_FUNC)(void *);
#define RUBY_DEFAULT_FREE ((RUBY_DATA_FUNC)-1)
#define RUBY_NEVER_FREE ((RUBY_DATA_FUNC)0)
#define RUBY_TYPED_DEFAULT_FREE RUBY_DEFAULT_FREE
#define RUBY_TYPED_NEVER_FREE RUBY_NEVER_FREE
#define RUBY_UNTYPED_DATA_FUNC(f) ((RUBY_DATA_FUNC)(f))
typedef struct rb_data_type_struct rb_data_type_t;
struct rb_data_type_struct {
  const char *wrap_struct_name;
  struct {
    RUBY_DATA_FUNC dmark;
    RUBY_DATA_FUNC dfree;
    size_t (*dsize)(const void *);
    RUBY_DATA_FUNC dcompact;
    void *reserved[1];
  } function;
  const rb_data_type_t *parent;
  void *data;
  VALUE flags;
};
#define RUBY_TYPED_FREE_IMMEDIATELY 1
#define RUBY_TYPED_FROZEN_SHAREABLE 0x100
#define RUBY_TYPED_WB_PROTECTED 0x20
#define RUBY_TYPED_EMBEDDABLE 2
#define RUBY_TYPED_DECL_MARKING 4
#define RUBY_FL_WB_PROTECTED RUBY_TYPED_WB_PROTECTED
#define RUBY_FL_FREEZE 0x800
#define FL_FREEZE RUBY_FL_FREEZE
#define RUBY_FL_EXIVAR 0x1000
#define FL_EXIVAR RUBY_FL_EXIVAR
#define RUBY_FL_USER1 0x4000
VALUE rb_data_typed_object_wrap(VALUE klass, void *datap, const rb_data_type_t *type);
VALUE rb_data_typed_object_zalloc(VALUE klass, size_t size, const rb_data_type_t *type);
VALUE rb_data_object_wrap(VALUE klass, void *datap, RUBY_DATA_FUNC dmark, RUBY_DATA_FUNC dfree);
VALUE rb_data_object_zalloc(VALUE klass, size_t size, RUBY_DATA_FUNC dmark, RUBY_DATA_FUNC dfree);
void *rb_check_typeddata(VALUE obj, const rb_data_type_t *type);
int rb_typeddata_is_kind_of(VALUE obj, const rb_data_type_t *type);
int rb_typeddata_inherited_p(const rb_data_type_t *child, const rb_data_type_t *parent);
void **rb_cx_data_slot(VALUE obj);
const rb_data_type_t *rb_cx_data_type(VALUE obj);
int rb_cx_typeddata_p(VALUE obj);
#define DATA_PTR(obj) (*rb_cx_data_slot((VALUE)(obj)))
#define RDATA_PTR(obj) DATA_PTR(obj)
#define RTYPEDDATA_DATA(obj) DATA_PTR(obj)
#define RTYPEDDATA_GET_DATA(obj) DATA_PTR(obj)
#define RTYPEDDATA_TYPE(obj) rb_cx_data_type((VALUE)(obj))
#define RTYPEDDATA_P(obj) rb_cx_typeddata_p((VALUE)(obj))
#define RB_TYPEDDATA_P(obj) (RB_TYPE_P((obj), T_DATA) && RTYPEDDATA_P(obj))
#define rb_data_type_t_struct rb_data_type_struct
#define TypedData_Wrap_Struct(klass, data_type, sval) rb_data_typed_object_wrap((klass), (sval), (data_type))
#define TypedData_Make_Struct0(result, klass, type, size, data_type, sval) \
  VALUE result = rb_data_typed_object_zalloc((klass), (size), (data_type)); \
  (sval) = (type *)DATA_PTR(result)
#define TypedData_Make_Struct(klass, type, data_type, sval) \
  ((sval) = (type *)rb_cx_typed_make_ptr(sizeof(type), (data_type)), rb_cx_typed_make_finish((klass), (sval), (data_type)))
void *rb_cx_typed_make_ptr(size_t size, const rb_data_type_t *type);
VALUE rb_cx_typed_make_finish(VALUE klass, void *p, const rb_data_type_t *type);
#define TypedData_Get_Struct(obj, type, data_type, sval) ((sval) = (type *)rb_check_typeddata((obj), (data_type)))
#define RTYPEDDATA_EMBEDDED_P(obj) 0
#define Data_Wrap_Struct(klass, mark, free, sval) \
  rb_data_object_wrap((klass), (sval), (RUBY_DATA_FUNC)(mark), (RUBY_DATA_FUNC)(free))
#define Data_Make_Struct(klass, type, mark, free, sval) \
  ((sval) = (type *)rb_cx_typed_make_ptr(sizeof(type), NULL), \
   rb_data_object_wrap((klass), (sval), (RUBY_DATA_FUNC)(mark), (RUBY_DATA_FUNC)(free)))
#define Data_Get_Struct(obj, type, sval) ((sval) = (type *)rb_cx_data_get((obj)))
void *rb_cx_data_get(VALUE obj);
#define rb_data_object_alloc rb_data_object_wrap
#define rb_data_typed_object_alloc rb_data_typed_object_wrap

/* ---- miscellany ---- */
void rb_ext_ractor_safe(bool flag);
void rb_ext_resolve_symbol(const char *feature, const char *symbol);
VALUE rb_require(const char *feature);
VALUE rb_f_require(VALUE self, VALUE feature);
void rb_set_end_proc(void (*func)(VALUE), VALUE data);
void ruby_init(void);
int ruby_native_thread_p(void);
VALUE rb_mutex_new(void);
VALUE rb_mutex_lock(VALUE mutex);
VALUE rb_mutex_unlock(VALUE mutex);
VALUE rb_mutex_synchronize(VALUE mutex, VALUE (*func)(VALUE), VALUE arg);
VALUE rb_thread_current(void);
void rb_thread_check_ints(void);
void rb_thread_schedule(void);
int rb_thread_alone(void);
VALUE rb_marshal_dump(VALUE obj, VALUE port);
VALUE rb_marshal_load(VALUE port);
VALUE rb_io_write(VALUE io, VALUE str);
VALUE rb_io_puts(int argc, const VALUE *argv, VALUE out);
VALUE rb_p(VALUE obj);
extern VALUE rb_stdout, rb_stderr, rb_stdin, rb_fs, rb_output_fs, rb_rs, rb_default_rs, rb_output_rs;
int rb_safe_level(void);
#define ruby_verbose (*rb_cx_verbose())
#define ruby_debug (*rb_cx_debug())
VALUE *rb_cx_verbose(void);
VALUE *rb_cx_debug(void);
#define RB_LIKELY(x) __builtin_expect(!!(x), 1)
#define RB_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define LIKELY RB_LIKELY
#define UNLIKELY RB_UNLIKELY
#define RUBY_ATTR_NORETURN __attribute__((noreturn))
#define NORETURN(x) __attribute__((noreturn)) x
#define DEPRECATED(x) x
#define NOINLINE(x) __attribute__((noinline)) x
#define ALWAYS_INLINE(x) __attribute__((always_inline)) x
#define PRINTF_ARGS(decl, s, f) decl __attribute__((format(printf, s, f)))
#define RUBY_EXTERN extern
#define InitVM(ext) { void InitVM_##ext(void); InitVM_##ext(); }
#define STRINGIZE0(expr) #expr
#define STRINGIZE(expr) STRINGIZE0(expr)
#define TOKEN_PASTE(x, y) x##y
#define numberof(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define RUBY_ALIAS_FUNCTION(prot, name, args) prot { return name args; }
#define RUBY_FUNC_NONNULL(n, x) x
#define RBIMPL_ATTR_NORETURN() __attribute__((noreturn))
#define RBIMPL_ATTR_MAYBE_UNUSED() __attribute__((unused))
#define MAYBE_UNUSED(x) __attribute__((unused)) x
#define RUBY_UNREACHABLE_RETURN(val) return (val)
#define UNREACHABLE __builtin_unreachable()
#define UNREACHABLE_RETURN(val) __builtin_unreachable()
#define RB_DEBUG_COUNTER_INC(x) ((void)0)
#define STATIC_ASSERT(name, expr) _Static_assert((expr), #name)
#define RUBY_ASSERT(expr) ((void)0)
#define RUBY_ASSERT_ALWAYS(expr) ((void)0)
#define RUBY_FUNC_EXPORTED
#define RUBY_SYMBOL_EXPORT_BEGIN
#define RUBY_SYMBOL_EXPORT_END
#define ISSPACE(c) rb_isspace((unsigned char)(c))
#define ISDIGIT(c) ((unsigned)((unsigned char)(c) - '0') < 10u)
#define ISALPHA(c) ((unsigned)(((unsigned char)(c) | 0x20) - 'a') < 26u)
#define ISALNUM(c) (ISALPHA(c) || ISDIGIT(c))
#define ISUPPER(c) ((unsigned)((unsigned char)(c) - 'A') < 26u)
#define ISLOWER(c) ((unsigned)((unsigned char)(c) - 'a') < 26u)
#define ISXDIGIT(c) (ISDIGIT(c) || (unsigned)(((unsigned char)(c) | 0x20) - 'a') < 6u)
#define ISPRINT(c) ((unsigned)((unsigned char)(c) - 0x20) < 0x5fu)
#define ISASCII(c) ((unsigned char)(c) < 128)
#define TOUPPER(c) (ISLOWER(c) ? (c) - 32 : (c))
#define TOLOWER(c) (ISUPPER(c) ? (c) + 32 : (c))
#define rb_isspace(c) ((c) == ' ' || (unsigned)((c) - '\t') < 5u)
#define rb_isdigit(c) ISDIGIT(c)
#define rb_isxdigit(c) ISXDIGIT(c)
/* CRuby's ruby/util.h: object-like, so an extension may #define strncasecmp STRNCASECMP (date does) */
int ruby_strcasecmp(const char *s1, const char *s2);
int ruby_strncasecmp(const char *s1, const char *s2, size_t n);
#define STRCASECMP ruby_strcasecmp
#define STRNCASECMP ruby_strncasecmp
#define ruby_scan_hex(s, n, r) rb_cx_scan_hex((s), (n), (r))
unsigned long rb_cx_scan_hex(const char *s, size_t len, size_t *retlen);
unsigned long ruby_strtoul(const char *str, char **endptr, int base);
double ruby_strtod(const char *str, char **endptr);
#define STRTOUL(s, e, b) ruby_strtoul((s), (e), (b))
#define rb_long2int(n) ((int)(n))
#define FL_TEST(obj, f) 0
#define FL_SET(obj, f) ((void)0)
#define FL_UNSET(obj, f) ((void)0)
#define RBASIC(obj) rb_cx_no_rbasic(obj)
void *rb_cx_no_rbasic(VALUE obj) __attribute__((noreturn));

/* ---- the layer's own entry points (the program's driver calls them; README.md) ---- */
/* binds the CRuby globals (rb_cObject, rb_eArgError, ...) to the runtime's classes and installs the native hook; call it
 * once the runtime runs (in the entry before the program's top level), then each extension's Init_ function */
void rb_cx_init(void);

#ifdef __cplusplus
}
#endif

#endif
