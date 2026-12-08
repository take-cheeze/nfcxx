/* The runtime's own declarations, shared by pyrt.c (Python's values) and pynp.c (numpy): the heap records, the error
 * exit, a string builder, argument binding, and the entry points of pynp.c that pyrt.c dispatches to.
 * The heap records are malloc'd and never freed: the runtime has no GC (a program that allocates in a loop keeps it all). */
#ifndef NFCXX_CPYTHON_PYRT_INT_H
#define NFCXX_CPYTHON_PYRT_INT_H

#include <stddef.h>
#include <stdint.h>

#include "pyrt.h"

typedef struct PyStr {
  int64_t len;
  char s[];   /* len bytes, then a NUL */
} PyStr;

typedef struct PyList {
  int64_t len, cap;
  PV *items;
} PyList;

typedef struct PyTuple {
  int64_t len;
  PV items[];
} PyTuple;

typedef struct PySlice {
  PV start, stop, step;
} PySlice;

typedef struct PyBound {
  const char *name;   /* the method's name */
  PV self;
} PyBound;

typedef struct PySeqIter {
  PV seq;
  int64_t next;
} PySeqIter;

enum { PYMOD_NUMPY = 0, PYMOD_LINALG = 1, PYMOD_RANDOM = 2 };

/* The arguments of a call: the positional ones, then the keyword ones with their names (kwn, nkw items). */
typedef struct Args {
  PV *pos;
  long npos;
  PV *kwv;
  PyTuple *kwn;
  long nkw;
} Args;

typedef struct Sb {
  char *p;
  size_t n, cap;
} Sb;

/* pyrt.c */
_Noreturn void pyrt_raise(const char *kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void *pyrt_alloc(size_t n);
void sb_putc(Sb *b, char c);
void sb_puts(Sb *b, const char *s);
void sb_putn(Sb *b, const char *s, size_t n);
void sb_printf(Sb *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *pyrt_type_name(const PV *v);
void pyrt_str_of(Sb *b, const PV *v);    /* str(v) */
void pyrt_repr_of(Sb *b, const PV *v);   /* repr(v) */
void pyrt_float_repr(Sb *b, double x);   /* repr of a float, as Python writes it */
/* The shortest decimal digits that read back as x (x finite and > 0): digits, and the exponent e with x = 0.DIGITS * 10^e. */
int pyrt_shortest(double x, char *digits, int *decpt);
void set_int(PV *dst, int64_t x);
void set_bool(PV *dst, int x);
void set_none(PV *dst);
void set_float(PV *dst, double x);
double pv_float(const PV *v);           /* the double of a FLOAT */
void set_str(PV *dst, const char *s, size_t n);
PyTuple *new_tuple(int64_t n);
void set_tuple(PV *dst, PyTuple *t);
PyList *new_list(int64_t n);
void list_append(PyList *l, const PV *v);
void set_list(PV *dst, PyList *l);
int str_eq(const PV *v, const char *s);  /* v is a str equal to s */
/* Binds a call's arguments to parameters: names[0..nparam), the first nreq of them required. A name that starts with '*'
 * takes the rest of the positional arguments (as a tuple, in out). out[k] is NULL for a parameter that was not given. */
void bind_args(const char *fname, const Args *a, const char *const *names, int nparam, int nreq, PV **out);
void no_kwargs(const char *fname, const Args *a);
/* An int (an int or a bool, or a numpy integer scalar) as int64; raises TypeError for anything else. */
int64_t pyrt_index(const PV *v);
/* Iterates a list, a tuple, a range iterator or an array (pynp.c): the length, and item i. */
int64_t pyrt_seq_len(const PV *v);
void pyrt_seq_item(const PV *v, int64_t i, PV *dst);
int pyrt_is_seq(const PV *v);           /* a list or a tuple */
int pyrt_equal(const PV *a, const PV *b);
/* Python's float floor division and modulo (b is not 0), which numpy's float loops also follow. */
void pyrt_float_divmod(double a, double b, double *floordiv, double *mod);
/* A slice's indices over a length: the first index, the step and the count. */
void pyrt_slice_indices(const PV *slice, int64_t len, int64_t *start, int64_t *step, int64_t *count);

/* pynp.c */
int np_is_np(const PV *v);              /* an NDARRAY or an NPSCALAR */
void np_binop(int op, PV *dst, PV *a, PV *b);
void np_cmp(int op, PV *dst, PV *a, PV *b);
void np_unop(int op, PV *dst, PV *a);
int np_truth(const PV *v);
int np_getattr(PV *dst, const PV *obj, const char *name);   /* 0: no such attribute */
int np_has_method(const PV *obj, const char *name);
void np_call_method(PV *dst, const char *name, const PV *self, const Args *a);
void np_call_func(PV *dst, int64_t id, const Args *a);
void np_call_dtype(PV *dst, const PV *dt, const Args *a);
void np_getitem(PV *dst, const PV *obj, const PV *key);
void np_setitem(const PV *obj, const PV *key, const PV *value);
int64_t np_len(const PV *v);
void np_item(const PV *v, int64_t i, PV *dst);
void np_str(Sb *b, const PV *v);
void np_repr(Sb *b, const PV *v);
int np_module_attr(PV *dst, int64_t module, const char *name);   /* 0: no such attribute */
int np_equal_dtype(const PV *a, const PV *b, int *eq);          /* 1 when a or b is a dtype (eq is set) */
double np_to_double(const PV *v, const char *what);   /* float() of an npscalar or a size-1 array */
int64_t np_to_int(const PV *v, const char *what);     /* int() */
int np_abs(PV *dst, const PV *v);                     /* abs(); 0 when v is not numpy's */
int np_round(PV *dst, const PV *v, const PV *ndigits); /* round(); 0 when v is not numpy's */

/* pyrandom.c: numpy.random's bit generators (the state of a RandomState or of a Generator). */
enum { RNG_MT19937 = 0, RNG_PCG64 = 1 };
typedef struct NpRng {
  int kind;
  uint32_t mt[624];   /* MT19937 */
  int pos;
  uint64_t state_hi, state_lo, inc_hi, inc_lo;   /* PCG64 */
  int has_uint32;
  uint32_t uinteger;
  int has_gauss;   /* RandomState's cached Gaussian */
  double gauss;
} NpRng;
void rng_seed_legacy(NpRng *r, uint32_t seed);
void rng_seed_pcg(NpRng *r, const uint32_t *entropy, int n);   /* SeedSequence(entropy) */
void rng_seed_entropy(NpRng *r, int kind);
uint32_t rng_next32(NpRng *r);
uint64_t rng_next64(NpRng *r);
double rng_double(NpRng *r);
double rng_legacy_gauss(NpRng *r);
double rng_standard_normal(NpRng *r);
uint64_t rng_bounded(NpRng *r, uint64_t rng, int use_masked);   /* in [0, rng] */
uint64_t rng_interval(NpRng *r, uint64_t max);

/* pyobj.c */
int64_t obj_len(const PV *v);                         /* a dict or a dict view */
void obj_item(const PV *v, int64_t i, PV *dst);
void obj_repr(Sb *b, const PV *v);
int obj_equal(const PV *a, const PV *b);              /* two dicts, or two views of the same kind */
int obj_getitem(PV *dst, const PV *obj, const PV *key);          /* 0: obj is no dict */
int obj_setitem(const PV *obj, const PV *key, const PV *value);  /* 0: obj is no dict */
int obj_has_method(const PV *obj, const char *name);
void obj_call_method(PV *dst, const char *name, const PV *self, const Args *a);
void obj_str_mod(PV *dst, const PV *fmt, const PV *args);   /* str % args */
void obj_sort(PV *items, int64_t n, int reverse);
int obj_builtin(const char *name);                    /* -1: no such builtin */
const char *obj_builtin_name(int k);
void obj_call_builtin(PV *dst, int k, const Args *a);

#endif /* NFCXX_CPYTHON_PYRT_INT_H */
