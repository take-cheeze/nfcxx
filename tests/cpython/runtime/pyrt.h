/* The value and the helpers of the CPython 3.13 Path B runtime (tools/cpython/cpy_lower.cpp lowers to these).
 * A PV is 32 bytes: a tag, then the payload words a, b, c. The tags are PV_* below; UNBOUND is 0, so zeroed memory is
 * an unbound name (and the NULL that CALL takes in place of a self). An INT holds a 64-bit integer in a; a BOOL holds 0 or 1
 * in a; an ITER (a range iterator) holds the next value in a, the stop in b and the step in c; a FLOAT holds the bits of a
 * double in a. The heap values (STR, LIST, TUPLE, ...) hold a pointer in a: pyrt_int.h has their records. numpy's values
 * (NDARRAY, NPSCALAR, DTYPE, NPFUNC and the numpy MODULE) are made by pynp.c. */
#ifndef NFCXX_CPYTHON_PYRT_H
#define NFCXX_CPYTHON_PYRT_H

#include <stdint.h>

typedef struct PV {
  int64_t tag;
  int64_t a;
  int64_t b;
  int64_t c;
} PV;

enum {
  PV_UNBOUND = 0,
  PV_INT = 1,
  PV_BOOL = 2,
  PV_NONE = 3,
  PV_FUNC = 4,      /* a module-level def: a is its index (only the lowering calls it) */
  PV_ITER = 5,      /* range() in a for loop */
  PV_FLOAT = 6,     /* a: the bits of the double */
  PV_STR = 7,       /* a: PyStr* */
  PV_LIST = 8,      /* a: PyList* */
  PV_TUPLE = 9,     /* a: PyTuple* */
  PV_SLICE = 10,    /* a: PySlice* */
  PV_MODULE = 11,   /* a: the module (PYMOD_*) */
  PV_BUILTIN = 12,  /* a: the builtin function (index into pyrt.c's table) */
  PV_NPFUNC = 13,   /* a: the numpy function (index into pynp.c's table) */
  PV_BOUND = 14,    /* a: PyBound* (a method with its self) */
  PV_NDARRAY = 15,  /* a: NdArray* */
  PV_NPSCALAR = 16, /* a: the bits of the value, b: the dtype (NPD_*) */
  PV_DTYPE = 17,    /* a: the dtype (NPD_*), b: 0 for the scalar type (np.float64), 1 for a dtype object */
  PV_ELLIPSIS = 18,
  PV_SEQITER = 19,  /* a: PySeqIter* (an iterator over a list, tuple or array) */
  PV_DICT = 20,     /* a: PyDict* (pyobj.c) */
  PV_DICTVIEW = 21, /* a: PyDict*, b: 0 keys(), 1 values(), 2 items() */
  PV_RNG = 22       /* a: NpRng* (a numpy.random.Generator) */
};

/* The module's code, lowered: pyf_0 runs the module, and pyf_K is the function defined K-th at module level. */
void pyf_0(PV *ret, PV *args);

/* Helpers the IR calls. Each one that raises a Python exception prints "Kind: message" on stderr and exits with 1. */
void pyrt_binop(long op, PV *dst, PV *a, PV *b);  /* op is BINARY_OP's argument (NB_*, 13 and up in place) */
void pyrt_cmp(long op, PV *dst, PV *a, PV *b);    /* 0 <, 1 <=, 2 ==, 3 !=, 4 >, 5 >= */
void pyrt_unop(long op, PV *dst, PV *a);          /* 0 unary -, 1 not, 2 bool(), 3 ~, 4 unary + */
int pyrt_truth(PV *a);
void pyrt_check_name(PV *g, const char *name);
void pyrt_check_local(PV *l, const char *name);
void pyrt_init_frame(PV *loc, long n);
void pyrt_range(PV *dst, long argc, PV *args);
int pyrt_for_iter(PV *it, PV *dst);
void pyrt_get_iter(PV *dst, PV *src);
/* A constant that is not a single word (a str, a tuple, ...), encoded by the lowering (see decode_const in pyrt.c). */
void pyrt_const(PV *dst, const char *enc);
void pyrt_builtin(PV *dst, const char *name);
void pyrt_import(PV *dst, const char *name, PV *fromlist);
void pyrt_getattr(PV *dst, PV *obj, const char *name);
/* LOAD_ATTR with the method bit: base[0] is the object; base[0] becomes the attribute (or the method), base[1] its self
 * (UNBOUND when there is none, as CPython's NULL). */
void pyrt_load_method(PV *base, const char *name);
/* CALL: base[0] is the callable, base[1] the self or UNBOUND, then the nargs arguments; the result goes to base[0].
 * pyrt_call_kw takes the tuple of keyword names, which name the last arguments. */
void pyrt_call(PV *base, long nargs);
void pyrt_call_kw(PV *base, long nargs, PV *kwnames);
void pyrt_build_list(PV *dst, PV *items, long n);
void pyrt_build_tuple(PV *dst, PV *items, long n);
void pyrt_list_extend(PV *list, PV *seq);
void pyrt_build_slice(PV *dst, PV *items, long n);
void pyrt_getitem(PV *dst, PV *obj, PV *key);
void pyrt_setitem(PV *obj, PV *key, PV *value);
void pyrt_getslice(PV *dst, PV *obj, PV *lo, PV *hi);
void pyrt_setslice(PV *obj, PV *lo, PV *hi, PV *value);
/* UNPACK_SEQUENCE: base[0] is the sequence; item i goes to base[n - 1 - i] (the first item ends on top). */
void pyrt_unpack(PV *base, long n);
/* pyobj.c: dicts, comprehensions' appends, `in`, `is`, `del x[k]`, and f-strings. */
void pyrt_build_map(PV *dst, PV *items, long n);            /* BUILD_MAP: items are key, value, key, value, ... */
void pyrt_build_const_key_map(PV *dst, PV *items, long n);  /* BUILD_CONST_KEY_MAP: n values, then the key tuple */
void pyrt_map_add(PV *dict, PV *key, PV *value);
void pyrt_dict_update(PV *dict, PV *src);
void pyrt_list_append(PV *list, PV *value);
void pyrt_contains(PV *dst, PV *item, PV *cont, long invert);
void pyrt_is(PV *dst, PV *a, PV *b, long invert);
void pyrt_delitem(PV *obj, PV *key);
void pyrt_convert(PV *dst, PV *v, long conv);               /* CONVERT_VALUE: 1 str(), 2 repr() */
void pyrt_format(PV *dst, PV *v, PV *spec);                 /* format(v, spec); spec UNBOUND for FORMAT_SIMPLE */
void pyrt_fill_args(PV *argv, const char *spec, PV *defaults, PV *kwdefaults);
void pyrt_build_string(PV *dst, PV *items, long n);
/* print(result) for the driver. */
void pyrt_print_result(PV *v);

#endif /* NFCXX_CPYTHON_PYRT_H */
