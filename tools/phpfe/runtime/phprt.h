/* The runtime of the PHP front end (tools/phpfe, docs/notes/php-pathb.md): the values the lowered IR computes on, and
 * the helpers it calls. A value is 16 bytes, the IR's (struct "PV"): the type tag at offset 0 (Zend's IS_* numbers) and
 * the payload at offset 8. A boolean is its tag (IS_FALSE, IS_TRUE); an integer is its value; a float is the bits of its
 * double; a string or array is the address of its object. Objects are never freed: an array has a reference count that
 * only grows, which is enough for PHP's copy-on-write value semantics (a shared array is copied before a write). */
#ifndef NFCXX_PHPRT_H
#define NFCXX_PHPRT_H

#include <stdint.h>

typedef struct PV {
  uint32_t tag;
  uint32_t pad;
  int64_t v;
} PV;

/* zend_types.h */
#define PHP_UNDEF 0u
#define PHP_NULL 1u
#define PHP_FALSE 2u
#define PHP_TRUE 3u
#define PHP_LONG 4u
#define PHP_DOUBLE 5u
#define PHP_STRING 6u
#define PHP_ARRAY 7u
/* Not a PHP value: the address of a variable, for a by-reference argument of a builtin (phprt_make_ref). */
#define PHP_REF 10u

/* Operators of phprt_binop and phprt_unop (the front end's numbering, php_lower.cpp). */
enum {
  PHPOP_ADD = 1, PHPOP_SUB, PHPOP_MUL, PHPOP_DIV, PHPOP_MOD, PHPOP_POW, PHPOP_CONCAT,
  PHPOP_BAND, PHPOP_BOR, PHPOP_BXOR, PHPOP_SL, PHPOP_SR,
  PHPOP_EQ, PHPOP_NE, PHPOP_IDENTICAL, PHPOP_NOT_IDENTICAL, PHPOP_LT, PHPOP_LE, PHPOP_GT, PHPOP_GE, PHPOP_SPACESHIP,
  PHPOP_NEG = 40, PHPOP_PLUS, PHPOP_BNOT, PHPOP_NOT, PHPOP_CAST_INT, PHPOP_CAST_DOUBLE, PHPOP_CAST_STRING,
  PHPOP_CAST_BOOL, PHPOP_CAST_ARRAY,
  PHPOP_PRE_INC = 60, PHPOP_PRE_DEC, PHPOP_POST_INC, PHPOP_POST_DEC
};

enum { PHPTYPE_INT = 1, PHPTYPE_FLOAT, PHPTYPE_STRING, PHPTYPE_BOOL, PHPTYPE_ARRAY, PHPTYPE_MIXED, PHPTYPE_VOID };

/* The lowered program's entry point: the top-level code of the file. */
void php_main(PV *ret);

void phprt_frame_init(PV *frame, int n);
/* Constants and unset(): the value at DST becomes null, a boolean, an integer, the double whose bits are BITS, or
 * undefined. */
void phprt_set_null(PV *dst);
void phprt_set_bool(PV *dst, int b);
void phprt_set_long(PV *dst, int64_t v);
void phprt_set_double_bits(PV *dst, int64_t bits);
void phprt_unset_var(PV *dst);
void phprt_str(PV *dst, const char *bytes, int64_t len);
/* dst = src: a copy (an array gains a reference, so a write to either copies it first). */
void phprt_assign(PV *dst, const PV *src);
void phprt_binop(int op, PV *dst, const PV *a, const PV *b);
void phprt_unop(int op, PV *dst, const PV *a);
/* ++ and --: VAR is changed; DST (NULL when unused) gets the value before (POST) or after (PRE). */
void phprt_incdec(int op, PV *var, PV *dst);
int phprt_truthy(const PV *v);
/* isset of a variable: defined and not null. */
int phprt_isset(const PV *v);
void phprt_echo(const PV *v);

/* Arrays. phprt_array_add appends (KEY NULL) or sets KEY in the array literal at ARR. phprt_dim_w returns the element of
 * CONTAINER at KEY (NULL: a new element at the end) for a write: an undefined or null container becomes an empty array,
 * and a shared array is copied first. phprt_dim_r reads CONTAINER[KEY] into DST; QUIET (for ?? and isset) neither warns
 * nor fails on a missing key or a non-array. phprt_isset_dim is isset(CONTAINER[KEY]). */
void phprt_new_array(PV *dst);
void phprt_array_add(PV *arr, const PV *key, const PV *val);
PV *phprt_dim_w(PV *container, const PV *key);
void phprt_dim_r(PV *dst, const PV *container, const PV *key, int quiet);
int phprt_isset_dim(const PV *container, const PV *key);
void phprt_unset_dim(PV *container, const PV *key);

/* foreach by value: ITER gets the array (a reference to it), POS its position. phprt_fe_fetch returns 0 at the end, else
 * assigns the next value to VAL and its key to KEY (when not NULL) and returns 1. */
void phprt_fe_reset(PV *iter, PV *pos, const PV *subject);
int phprt_fe_fetch(PV *iter, PV *pos, PV *key, PV *val);

/* Calls. phprt_check_args raises PHP's ArgumentCountError when fewer than REQUIRED arguments were passed to the user
 * function NAME. phprt_make_ref puts the address of TARGET in SLOT (a by-reference argument of a builtin).
 * phprt_builtin runs builtin ID of tools/phpfe/php_builtins.inc. */
void phprt_check_args(const char *name, int nargs, int required, int total);
void phprt_make_ref(PV *slot, PV *target);
/* A declared parameter or return type (TYPE: PHPTYPE_*), with NULLABLE for ?T: V is coerced in place as PHP's weak mode
 * does (STRICT: strict_types=1, where only int to float widens), or the TypeError is raised. ARGNO 0 is the return value
 * of FNAME; else PNAME is the parameter. */
void phprt_coerce(PV *v, int type, int nullable, int strict, const char *fname, int argno, const char *pname);
void phprt_builtin(int id, PV *ret, PV *args, int nargs);
/* exit/die: STATUS NULL is exit with no argument; a string is printed, an integer is the status. */
void phprt_exit(const PV *status);
/* A runtime error: `PHP Fatal error:  Uncaught KIND: MESSAGE` on stderr, status 255 (as the CLI with display_errors off). */
void phprt_fatal(const char *kind, const char *msg);

#endif /* NFCXX_PHPRT_H */
