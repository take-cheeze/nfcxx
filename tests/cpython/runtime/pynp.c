/* numpy for the CPython 3.13 Path B runtime: `import numpy` gives this module (pyrt.c dispatches to it). An array is an
 * NdArray: a dtype (bool, int64 or float64, numpy's defaults), a shape and strides over a buffer of 8-byte cells, so a
 * slice, a transpose or a reshape of a contiguous array is a view that shares the buffer, as numpy's are. Reductions keep
 * numpy's summation order (the pairwise sum over the inner run of the iteration, in memory order), and printing is numpy's
 * array2string (floatmode maxprec, precision 8, linewidth 75, threshold 1000), so values print as numpy prints them.
 * The other dtypes (float32, int32, ...) and complex numbers are refused at run time. docs/notes/cpython-pathb.md lists
 * what is here. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pyrt.h"
#include "pyrt_int.h"

enum { NPD_BOOL = 0, NPD_INT = 1, NPD_FLOAT = 2, NPD_NTYPES = 3 };
#define NP_MAXDIM 32

typedef union NpCell {
  double f;
  int64_t i;
} NpCell;

typedef struct NdArray {
  int dtype;
  int ndim;
  int64_t size;
  int64_t shape[NP_MAXDIM];
  int64_t strides[NP_MAXDIM];   /* in cells */
  NpCell *data;                 /* the cell of index (0, ..., 0) */
} NdArray;

static const char *const dtype_names[] = {"bool", "int64", "float64"};
/* dtypes that numpy has and this runtime does not: their names, so that a use is refused by name */
static const char *const unsupported_dtypes[] = {"float32", "float16", "int32", "int16", "int8", "uint8", "uint16",
                                                 "uint32", "uint64", "complex64", "complex128", "longdouble"};
enum { NUNSUP = sizeof unsupported_dtypes / sizeof unsupported_dtypes[0] };

static _Noreturn void not_lowered(const char *what) { pyrt_raise("RuntimeError", "%s is not lowered yet", what); }

static void *ptr_of(const PV *v) { return (void *)(intptr_t)v->a; }

/* ---- values ---- */

static NdArray *nd_new(int dtype, int ndim, const int64_t *shape) {
  if (ndim > NP_MAXDIM) pyrt_raise("ValueError", "maximum supported dimension for an ndarray is currently %d, found %d", NP_MAXDIM, ndim);
  NdArray *a = pyrt_alloc(sizeof(NdArray));
  a->dtype = dtype;
  a->ndim = ndim;
  int64_t size = 1;
  for (int k = 0; k < ndim; ++k) {
    if (shape[k] < 0) pyrt_raise("ValueError", "negative dimensions are not allowed");
    a->shape[k] = shape[k];
    size *= shape[k];
  }
  a->size = size;
  int64_t st = 1;
  for (int k = ndim - 1; k >= 0; --k) {
    a->strides[k] = st;
    st *= shape[k] ? shape[k] : 1;
  }
  a->data = pyrt_alloc((size_t)(size ? size : 1) * sizeof(NpCell));
  return a;
}

static NdArray *nd_view(const NdArray *a) {
  NdArray *v = pyrt_alloc(sizeof(NdArray));
  *v = *a;
  return v;
}

static void nd_fix_size(NdArray *a) {
  a->size = 1;
  for (int k = 0; k < a->ndim; ++k) a->size *= a->shape[k];
}

static int nd_contiguous(const NdArray *a) {
  int64_t st = 1;
  for (int k = a->ndim - 1; k >= 0; --k) {
    if (a->shape[k] != 1 && a->strides[k] != st) return 0;
    st *= a->shape[k];
  }
  return 1;
}

/* The cell of flat index i in C order. */
static NpCell *nd_cell(const NdArray *a, int64_t i) {
  int64_t off = 0;
  for (int k = a->ndim - 1; k >= 0; --k) {
    int64_t n = a->shape[k];
    off += (i % n) * a->strides[k];
    i /= n;
  }
  return a->data + off;
}

static double cell_f(int dt, const NpCell *c) { return dt == NPD_FLOAT ? c->f : (double)c->i; }

/* float to int64 as numpy's cast does on x86-64 (out of range and NaN give INT64_MIN). */
static int64_t f2i(double x) {
  if (!(x >= -9223372036854775808.0 && x < 9223372036854775808.0)) return INT64_MIN;
  return (int64_t)x;
}

static int64_t cell_i(int dt, const NpCell *c) { return dt == NPD_FLOAT ? f2i(c->f) : c->i; }

static void cell_store(int dt, NpCell *c, int srcdt, const NpCell *v) {
  if (dt == NPD_FLOAT) c->f = cell_f(srcdt, v);
  else if (dt == NPD_INT) c->i = cell_i(srcdt, v);
  else c->i = srcdt == NPD_FLOAT ? v->f != 0 : v->i != 0;
}

static void set_nd(PV *dst, NdArray *a) {
  dst->tag = PV_NDARRAY;
  dst->a = (int64_t)(intptr_t)a;
  dst->b = dst->c = 0;
}

static void set_scalar(PV *dst, int dt, NpCell c) {
  dst->tag = PV_NPSCALAR;
  dst->a = c.i;
  dst->b = dt;
  dst->c = 0;
  if (dt == NPD_BOOL) dst->a = c.i != 0;
}

static void set_scalar_f(PV *dst, double x) {
  NpCell c;
  c.f = x;
  set_scalar(dst, NPD_FLOAT, c);
}

static NpCell scalar_cell(const PV *v) {
  NpCell c;
  c.i = v->a;
  return c;
}

/* The result of an operation: an array, or the scalar of its one element when it is 0-d (as numpy's ufuncs give). */
static void set_result(PV *dst, NdArray *r) {
  if (r->ndim == 0) set_scalar(dst, r->dtype, r->data[0]);
  else set_nd(dst, r);
}

int np_is_np(const PV *v) { return v->tag == PV_NDARRAY || v->tag == PV_NPSCALAR; }

/* A Python scalar's dtype (the kind it gives to an operation): bool, int or float; -1 for other values. */
static int py_scalar_dtype(const PV *v) {
  switch (v->tag) {
    case PV_BOOL: return NPD_BOOL;
    case PV_INT: return NPD_INT;
    case PV_FLOAT: return NPD_FLOAT;
    default: return -1;
  }
}

static NdArray *nd_scalar(int dt, NpCell c) {
  NdArray *a = nd_new(dt, 0, NULL);
  a->data[0] = c;
  return a;
}

/* ---- dtypes ---- */

static _Noreturn void unsupported_dtype(int code) {
  char what[64];
  snprintf(what, sizeof what, "dtype %s", unsupported_dtypes[code - NPD_NTYPES]);
  not_lowered(what);
}

/* The dtype a value names (np.float64, a dtype, float, 'int64', ...); -1 for None. */
static int parse_dtype(const PV *v) {
  if (v->tag == PV_NONE) return -1;
  if (v->tag == PV_DTYPE) {
    if (v->a >= NPD_NTYPES) unsupported_dtype((int)v->a);
    return (int)v->a;
  }
  if (v->tag == PV_BUILTIN) {
    Sb b = {0};
    pyrt_repr_of(&b, v);
    if (strstr(b.p, "function float>")) return NPD_FLOAT;
    if (strstr(b.p, "function int>")) return NPD_INT;
    if (strstr(b.p, "function bool>")) return NPD_BOOL;
    pyrt_raise("TypeError", "Cannot interpret '%s' as a data type", b.p);
  }
  if (v->tag == PV_STR) {
    const char *s = ((const PyStr *)ptr_of(v))->s;
    static const struct {
      const char *name;
      int dt;
    } names[] = {{"float64", NPD_FLOAT}, {"f8", NPD_FLOAT}, {"float", NPD_FLOAT}, {"double", NPD_FLOAT}, {"d", NPD_FLOAT},
                 {"int64", NPD_INT},     {"i8", NPD_INT},   {"int", NPD_INT},     {"long", NPD_INT},    {"q", NPD_INT},
                 {"bool", NPD_BOOL},     {"?", NPD_BOOL},   {"b1", NPD_BOOL}};
    for (size_t k = 0; k < sizeof names / sizeof names[0]; ++k) {
      if (!strcmp(names[k].name, s)) return names[k].dt;
    }
    for (int k = 0; k < NUNSUP; ++k) {
      if (!strcmp(unsupported_dtypes[k], s)) unsupported_dtype(NPD_NTYPES + k);
    }
    pyrt_raise("TypeError", "data type '%s' not understood", s);
  }
  Sb b = {0};
  pyrt_repr_of(&b, v);
  pyrt_raise("TypeError", "Cannot interpret '%s' as a data type", b.p);
}

static void set_dtype(PV *dst, int dt, int obj) {
  dst->tag = PV_DTYPE;
  dst->a = dt;
  dst->b = obj;
  dst->c = 0;
}

int np_equal_dtype(const PV *a, const PV *b, int *eq) {
  if (a->tag != PV_DTYPE && b->tag != PV_DTYPE) return 0;
  if (a->tag == PV_DTYPE && b->tag == PV_DTYPE) {
    /* a dtype equals its scalar type and another dtype of the same type; two scalar types are equal when the same */
    *eq = a->a == b->a;
    return 1;
  }
  const PV *d = a->tag == PV_DTYPE ? a : b, *o = a->tag == PV_DTYPE ? b : a;
  if (!d->b || (o->tag != PV_STR && o->tag != PV_BUILTIN)) {
    *eq = 0;
    return 1;
  }
  *eq = parse_dtype(o) == d->a;
  return 1;
}

/* ---- arrays from Python values ---- */

static void shape_text(Sb *b, int ndim, const int64_t *shape, int spaced) {
  sb_putc(b, '(');
  for (int k = 0; k < ndim; ++k) {
    if (k) sb_puts(b, spaced ? ", " : ",");
    sb_printf(b, "%lld", (long long)shape[k]);
  }
  if (ndim == 1) sb_putc(b, ',');
  sb_putc(b, ')');
}

/* The shape and dtype of nested lists and tuples (and arrays and scalars in them), for np.array. */
static void infer(const PV *v, int depth, int *ndim, int64_t *shape, int *dt, int *ragged) {
  if (v->tag == PV_NDARRAY) {
    const NdArray *a = ptr_of(v);
    if (depth + a->ndim > NP_MAXDIM) pyrt_raise("ValueError", "too many dimensions");
    if (*ndim < 0) {
      *ndim = depth + a->ndim;
      for (int k = 0; k < a->ndim; ++k) shape[depth + k] = a->shape[k];
    } else if (*ndim != depth + a->ndim) {
      *ragged = *ragged < 0 || depth < *ragged ? depth : *ragged;
    } else {
      for (int k = 0; k < a->ndim; ++k) {
        if (shape[depth + k] != a->shape[k]) *ragged = (*ragged < 0 || depth + k < *ragged) ? depth + k : *ragged;
      }
    }
    if (a->dtype > *dt) *dt = a->dtype;
    return;
  }
  if (pyrt_is_seq(v)) {
    int64_t n = pyrt_seq_len(v);
    if (*ndim >= 0 && *ndim <= depth) {
      *ragged = (*ragged < 0 || depth < *ragged) ? depth : *ragged;
      return;
    }
    if (*ndim < 0 && n == 0) {
      *ndim = depth + 1;
      shape[depth] = 0;
      return;
    }
    if (*ndim < 0 || shape[depth] < 0) shape[depth] = n;
    else if (shape[depth] != n) *ragged = (*ragged < 0 || depth < *ragged) ? depth : *ragged;
    if (depth + 1 > NP_MAXDIM) pyrt_raise("ValueError", "too many dimensions");
    for (int64_t i = 0; i < n; ++i) {
      PV x;
      pyrt_seq_item(v, i, &x);
      infer(&x, depth + 1, ndim, shape, dt, ragged);
    }
    return;
  }
  int sdt = v->tag == PV_NPSCALAR ? (int)v->b : py_scalar_dtype(v);
  if (sdt < 0) {
    if (v->tag == PV_STR) not_lowered("an array of str");
    if (v->tag == PV_NONE) not_lowered("an array of objects (dtype=object)");
    pyrt_raise("TypeError", "float() argument must be a string or a real number, not '%s'", pyrt_type_name(v));
  }
  if (*ndim < 0) *ndim = depth;
  else if (*ndim != depth) *ragged = (*ragged < 0 || depth < *ragged) ? depth : *ragged;
  if (sdt > *dt) *dt = sdt;
}

static void fill_from(const PV *v, NdArray *a, int64_t *pos) {
  if (v->tag == PV_NDARRAY) {
    const NdArray *s = ptr_of(v);
    for (int64_t i = 0; i < s->size; ++i) cell_store(a->dtype, &a->data[(*pos)++], s->dtype, nd_cell(s, i));
    return;
  }
  if (pyrt_is_seq(v)) {
    int64_t n = pyrt_seq_len(v);
    for (int64_t i = 0; i < n; ++i) {
      PV x;
      pyrt_seq_item(v, i, &x);
      fill_from(&x, a, pos);
    }
    return;
  }
  NpCell c;
  int sdt;
  if (v->tag == PV_NPSCALAR) {
    c = scalar_cell(v);
    sdt = (int)v->b;
  } else if (v->tag == PV_FLOAT) {
    c.f = pv_float(v);
    sdt = NPD_FLOAT;
  } else {
    c.i = v->a;
    sdt = v->tag == PV_BOOL ? NPD_BOOL : NPD_INT;
  }
  cell_store(a->dtype, &a->data[(*pos)++], sdt, &c);
}

static NdArray *nd_astype(const NdArray *a, int dt);

/* np.array(v, dtype): always a new array. */
static NdArray *array_from(const PV *v, int dt) {
  if (v->tag == PV_NDARRAY) return nd_astype(ptr_of(v), dt < 0 ? ((const NdArray *)ptr_of(v))->dtype : dt);
  int ndim = -1, ragged = -1, idt = NPD_BOOL;
  int64_t shape[NP_MAXDIM];
  for (int k = 0; k < NP_MAXDIM; ++k) shape[k] = -1;
  infer(v, 0, &ndim, shape, &idt, &ragged);
  if (ragged >= 0) {
    Sb b = {0};
    shape_text(&b, ragged, shape, 1);
    pyrt_raise("ValueError",
               "setting an array element with a sequence. The requested array has an inhomogeneous shape after %d "
               "dimensions. The detected shape was %s + inhomogeneous part.",
               ragged, b.p);
  }
  if (ndim < 0) ndim = 0;
  for (int k = 0; k < ndim; ++k) {
    if (shape[k] < 0) shape[k] = 0;
  }
  /* an empty list gives float64, as numpy's default */
  int64_t size = 1;
  for (int k = 0; k < ndim; ++k) size *= shape[k];
  if (size == 0 && pyrt_is_seq(v) && idt == NPD_BOOL) idt = NPD_FLOAT;
  NdArray *a = nd_new(dt < 0 ? idt : dt, ndim, shape);
  int64_t pos = 0;
  fill_from(v, a, &pos);
  return a;
}

/* An operand as an array: an array itself, a numpy scalar or a Python number as a 0-d array (weak is set for a Python
 * number, whose kind does not decide the result's dtype beyond its kind), a list or tuple as np.array. */
static NdArray *as_array(const PV *v, int *weak) {
  if (weak) *weak = 0;
  if (v->tag == PV_NDARRAY) return ptr_of(v);
  if (v->tag == PV_NPSCALAR) return nd_scalar((int)v->b, scalar_cell(v));
  int sdt = py_scalar_dtype(v);
  if (sdt >= 0) {
    NpCell c;
    if (sdt == NPD_FLOAT) c.f = pv_float(v);
    else c.i = v->a;
    if (weak) *weak = 1;
    return nd_scalar(sdt, c);
  }
  if (pyrt_is_seq(v)) return array_from(v, -1);
  if (v->tag == PV_ITER) {
    int64_t n = pyrt_seq_len(v);
    NdArray *a = nd_new(NPD_INT, 1, &n);
    for (int64_t i = 0; i < n; ++i) a->data[i].i = v->a + i * v->c;
    return a;
  }
  if (v->tag == PV_STR) not_lowered("an array of str");
  if (v->tag == PV_NONE) not_lowered("an array of objects (dtype=object)");
  pyrt_raise("TypeError", "unsupported operand type for numpy: '%s'", pyrt_type_name(v));
}

static NdArray *nd_copy(const NdArray *a) {
  NdArray *r = nd_new(a->dtype, a->ndim, a->shape);
  for (int64_t i = 0; i < a->size; ++i) r->data[i] = *nd_cell(a, i);
  return r;
}

static NdArray *nd_astype(const NdArray *a, int dt) {
  NdArray *r = nd_new(dt, a->ndim, a->shape);
  for (int64_t i = 0; i < a->size; ++i) cell_store(dt, &r->data[i], a->dtype, nd_cell(a, i));
  return r;
}

/* A C-contiguous array with a's elements: a itself when it is one. */
static NdArray *nd_contig(const NdArray *a) { return nd_contiguous(a) ? (NdArray *)a : nd_copy(a); }

/* ---- broadcasting ---- */

static _Noreturn void broadcast_error(int n, NdArray *const *ops) {
  Sb b = {0};
  for (int k = 0; k < n; ++k) {
    shape_text(&b, ops[k]->ndim, ops[k]->shape, 0);
    sb_putc(&b, ' ');
  }
  pyrt_raise("ValueError", "operands could not be broadcast together with shapes %s", b.p);
}

static int broadcast_shape(int n, NdArray *const *ops, int64_t *shape) {
  int nd = 0;
  for (int k = 0; k < n; ++k) {
    if (ops[k]->ndim > nd) nd = ops[k]->ndim;
  }
  for (int d = 0; d < nd; ++d) shape[d] = 1;
  for (int k = 0; k < n; ++k) {
    const NdArray *a = ops[k];
    for (int d = 0; d < a->ndim; ++d) {
      int64_t *s = &shape[nd - a->ndim + d];
      int64_t m = a->shape[d];
      if (*s == 1) *s = m;
      else if (m != 1 && m != *s) broadcast_error(n, ops);
    }
  }
  return nd;
}

/* The strides of a seen with the shape (nd, shape): 0 along the broadcast axes. */
static void broadcast_strides(const NdArray *a, int nd, const int64_t *shape, int64_t *st) {
  for (int d = 0; d < nd; ++d) {
    int k = d - (nd - a->ndim);
    st[d] = (k < 0 || (a->shape[k] == 1 && shape[d] != 1)) ? 0 : a->strides[k];
  }
}

/* An iterator over a shape in C order, keeping a cell pointer per operand. */
typedef struct NpIter {
  int nd, nop;
  int64_t shape[NP_MAXDIM], idx[NP_MAXDIM];
  int64_t st[4][NP_MAXDIM];
  NpCell *p[4];
} NpIter;

static void iter_init(NpIter *it, int nd, const int64_t *shape, int nop, NdArray *const *ops) {
  it->nd = nd;
  it->nop = nop;
  for (int d = 0; d < nd; ++d) {
    it->shape[d] = shape[d];
    it->idx[d] = 0;
  }
  for (int k = 0; k < nop; ++k) {
    broadcast_strides(ops[k], nd, shape, it->st[k]);
    it->p[k] = ops[k]->data;
  }
}

static void iter_next(NpIter *it) {
  for (int d = it->nd - 1; d >= 0; --d) {
    if (++it->idx[d] < it->shape[d]) {
      for (int k = 0; k < it->nop; ++k) it->p[k] += it->st[k][d];
      return;
    }
    it->idx[d] = 0;
    for (int k = 0; k < it->nop; ++k) it->p[k] -= it->st[k][d] * (it->shape[d] - 1);
  }
}

/* Copies src (broadcast to dst's shape) into dst, casting to dst's dtype. */
static void nd_assign(NdArray *dst, const NdArray *src) {
  int64_t shape[NP_MAXDIM];
  NdArray *ops[2] = {dst, (NdArray *)src};
  int nd = broadcast_shape(2, ops, shape);
  if (nd != dst->ndim) {
    Sb b = {0}, c = {0};
    shape_text(&b, src->ndim, src->shape, 1);
    shape_text(&c, dst->ndim, dst->shape, 1);
    pyrt_raise("ValueError", "could not broadcast input array from shape %s into shape %s", b.p, c.p);
  }
  for (int d = 0; d < nd; ++d) {
    if (shape[d] != dst->shape[d]) {
      Sb b = {0}, c = {0};
      shape_text(&b, src->ndim, src->shape, 1);
      shape_text(&c, dst->ndim, dst->shape, 1);
      pyrt_raise("ValueError", "could not broadcast input array from shape %s into shape %s", b.p, c.p);
    }
  }
  /* the source is copied first when it shares memory with the destination */
  NdArray *s = nd_copy(src);
  NpIter it;
  NdArray *o2[2] = {dst, s};
  iter_init(&it, nd, shape, 2, o2);
  for (int64_t i = 0; i < dst->size; ++i, iter_next(&it)) cell_store(dst->dtype, it.p[0], s->dtype, it.p[1]);
}

/* ---- element-wise operations (ufuncs) ---- */

/* Binary operations: BINARY_OP's NB_* numbers (0..12), then the ufuncs that are no operator. */
enum {
  OP_ADD = 0, OP_AND = 1, OP_FLOORDIV = 2, OP_LSHIFT = 3, OP_MATMUL = 4, OP_MUL = 5, OP_MOD = 6, OP_OR = 7, OP_POW = 8,
  OP_RSHIFT = 9, OP_SUB = 10, OP_DIV = 11, OP_XOR = 12,
  OP_MAXIMUM = 20, OP_MINIMUM, OP_ARCTAN2, OP_HYPOT, OP_LAND, OP_LOR, OP_LXOR, OP_FMOD,
  OP_LT = 30, OP_LE, OP_EQ, OP_NE, OP_GT, OP_GE
};

static const char *ufunc_name(int op) {
  switch (op) {
    case OP_ADD: return "add";
    case OP_AND: return "bitwise_and";
    case OP_FLOORDIV: return "floor_divide";
    case OP_LSHIFT: return "left_shift";
    case OP_MUL: return "multiply";
    case OP_MOD: return "remainder";
    case OP_OR: return "bitwise_or";
    case OP_POW: return "power";
    case OP_RSHIFT: return "right_shift";
    case OP_SUB: return "subtract";
    case OP_DIV: return "divide";
    case OP_XOR: return "bitwise_xor";
    case OP_MAXIMUM: return "maximum";
    case OP_MINIMUM: return "minimum";
    case OP_ARCTAN2: return "arctan2";
    case OP_HYPOT: return "hypot";
    case OP_LAND: return "logical_and";
    case OP_LOR: return "logical_or";
    case OP_LXOR: return "logical_xor";
    case OP_FMOD: return "fmod";
    default: return "comparison";
  }
}

static _Noreturn void no_loop(int op) {
  pyrt_raise("TypeError",
             "ufunc '%s' not supported for the input types, and the inputs could not be safely coerced to any supported "
             "types according to the casting rule ''safe''",
             ufunc_name(op));
}

/* The dtype an operation computes in (*cdt) and gives (the return value). */
static int binop_dtype(int op, int da, int db, int *cdt) {
  int c = da > db ? da : db;
  *cdt = c;
  if (op >= OP_LT) return NPD_BOOL;
  switch (op) {
    case OP_LAND:
    case OP_LOR:
    case OP_LXOR: return NPD_BOOL;
    case OP_DIV:
    case OP_ARCTAN2:
    case OP_HYPOT:
      if (c == NPD_BOOL && op != OP_DIV) not_lowered("a float16 result (a ufunc of two bool arrays)");
      *cdt = NPD_FLOAT;
      return NPD_FLOAT;
    case OP_SUB:
      if (c == NPD_BOOL) {
        pyrt_raise("TypeError", "numpy boolean subtract, the `-` operator, is not supported, use the bitwise_xor, the `^` "
                                "operator, or the logical_xor function instead.");
      }
      return c;
    case OP_FLOORDIV:
    case OP_MOD:
    case OP_POW:
    case OP_FMOD:
    case OP_LSHIFT:
    case OP_RSHIFT:
      if (c == NPD_BOOL) not_lowered("an int8 result (an arithmetic ufunc of two bool arrays)");
      if (c == NPD_FLOAT && (op == OP_LSHIFT || op == OP_RSHIFT)) no_loop(op);
      return c;
    case OP_AND:
    case OP_OR:
    case OP_XOR:
      if (c == NPD_FLOAT) no_loop(op);
      return c;
    default: return c;
  }
}

static int64_t ipow(int64_t x, int64_t y) {
  uint64_t r = 1, b = (uint64_t)x;
  while (y > 0) {
    if (y & 1) r *= b;
    b *= b;
    y >>= 1;
  }
  return (int64_t)r;
}

static void elem_binop(int op, int cdt, int odt, const NpCell *x, int dx, const NpCell *y, int dy, NpCell *out) {
  if (cdt == NPD_FLOAT) {
    double a = cell_f(dx, x), b = cell_f(dy, y), r = 0;
    int cmp = -1;
    switch (op) {
      case OP_ADD: r = a + b; break;
      case OP_SUB: r = a - b; break;
      case OP_MUL: r = a * b; break;
      case OP_DIV: r = a / b; break;
      case OP_FLOORDIV:
      case OP_MOD: {
        if (b == 0) {
          r = op == OP_FLOORDIV ? a / b : fmod(a, b);
        } else {
          double fd, m;
          pyrt_float_divmod(a, b, &fd, &m);
          r = op == OP_FLOORDIV ? fd : m;
        }
        break;
      }
      case OP_FMOD: r = fmod(a, b); break;
      case OP_POW: r = pow(a, b); break;
      case OP_MAXIMUM: r = (a >= b || isnan(a)) ? a : b; break;
      case OP_MINIMUM: r = (a <= b || isnan(a)) ? a : b; break;
      case OP_ARCTAN2: r = atan2(a, b); break;
      case OP_HYPOT: r = hypot(a, b); break;
      case OP_LAND: cmp = a != 0 && b != 0; break;
      case OP_LOR: cmp = a != 0 || b != 0; break;
      case OP_LXOR: cmp = (a != 0) != (b != 0); break;
      case OP_LT: cmp = a < b; break;
      case OP_LE: cmp = a <= b; break;
      case OP_EQ: cmp = a == b; break;
      case OP_NE: cmp = a != b; break;
      case OP_GT: cmp = a > b; break;
      case OP_GE: cmp = a >= b; break;
      default: no_loop(op);
    }
    if (odt == NPD_BOOL) out->i = cmp;
    else out->f = r;
    return;
  }
  int64_t a = cell_i(dx, x), b = cell_i(dy, y), r = 0;
  int cmp = -1;
  switch (op) {
    case OP_ADD: r = cdt == NPD_BOOL ? (a || b) : (int64_t)((uint64_t)a + (uint64_t)b); break;
    case OP_SUB: r = (int64_t)((uint64_t)a - (uint64_t)b); break;
    case OP_MUL: r = cdt == NPD_BOOL ? (a && b) : (int64_t)((uint64_t)a * (uint64_t)b); break;
    case OP_FLOORDIV:
      if (b == 0) r = 0;
      else if (b == -1) r = (int64_t)(0 - (uint64_t)a);
      else {
        r = a / b;
        if (a % b != 0 && ((a < 0) != (b < 0))) r -= 1;
      }
      break;
    case OP_MOD:
      if (b == 0 || b == -1) r = 0;
      else {
        r = a % b;
        if (r != 0 && ((r < 0) != (b < 0))) r += b;
      }
      break;
    case OP_FMOD: r = (b == 0 || b == -1) ? 0 : a % b; break;
    case OP_POW:
      if (b < 0) pyrt_raise("ValueError", "Integers to negative integer powers are not allowed.");
      r = ipow(a, b);
      break;
    case OP_AND: r = a & b; break;
    case OP_OR: r = a | b; break;
    case OP_XOR: r = a ^ b; break;
    case OP_LSHIFT: r = (b < 0 || b >= 64) ? 0 : (int64_t)((uint64_t)a << b); break;
    case OP_RSHIFT: r = (b < 0 || b >= 64) ? (a < 0 ? -1 : 0) : (a >> b); break;
    case OP_MAXIMUM: r = a >= b ? a : b; break;
    case OP_MINIMUM: r = a <= b ? a : b; break;
    case OP_LAND: cmp = a && b; break;
    case OP_LOR: cmp = a || b; break;
    case OP_LXOR: cmp = !a != !b; break;
    case OP_LT: cmp = a < b; break;
    case OP_LE: cmp = a <= b; break;
    case OP_EQ: cmp = a == b; break;
    case OP_NE: cmp = a != b; break;
    case OP_GT: cmp = a > b; break;
    case OP_GE: cmp = a >= b; break;
    default: no_loop(op);
  }
  if (odt == NPD_BOOL) out->i = cmp >= 0 ? cmp : r != 0;
  else if (odt == NPD_FLOAT) out->f = (double)r;
  else out->i = r;
}

static NdArray *nd_binop(int op, const NdArray *a, const NdArray *b, NdArray *out) {
  int cdt, odt = binop_dtype(op, a->dtype, b->dtype, &cdt);
  NdArray *ops[3] = {(NdArray *)a, (NdArray *)b, NULL};
  int64_t shape[NP_MAXDIM];
  int nd = broadcast_shape(2, ops, shape);
  if (out) {
    /* in place (a += b): the result must have out's shape, and cast to out's dtype as numpy's same_kind rule allows */
    int same = nd == out->ndim;
    for (int d = 0; same && d < nd; ++d) same = shape[d] == out->shape[d];
    if (!same) {
      Sb b1 = {0}, b2 = {0}, b3 = {0};
      shape_text(&b1, out->ndim, out->shape, 0);
      shape_text(&b2, b->ndim, b->shape, 0);
      shape_text(&b3, nd, shape, 0);
      pyrt_raise("ValueError", "non-broadcastable output operand with shape %s doesn't match the broadcast shape %s",
                 b1.p, b3.p);
    }
    if (odt > out->dtype) {
      pyrt_raise("numpy._core._exceptions._UFuncOutputCastingError",
                 "Cannot cast ufunc '%s' output from dtype('%s') to dtype('%s') with casting rule 'same_kind'",
                 ufunc_name(op), dtype_names[odt], dtype_names[out->dtype]);
    }
    /* the operands are read before out is written where they overlap: copy them first */
    NdArray *ca = nd_copy(a), *cb = nd_copy(b);
    ops[0] = out;
    ops[1] = ca;
    ops[2] = cb;
    NpIter it;
    iter_init(&it, nd, shape, 3, ops);
    for (int64_t i = 0; i < out->size; ++i, iter_next(&it)) {
      NpCell r;
      elem_binop(op, cdt, odt, it.p[1], ca->dtype, it.p[2], cb->dtype, &r);
      cell_store(out->dtype, it.p[0], odt, &r);
    }
    return out;
  }
  NdArray *r = nd_new(odt, nd, shape);
  ops[0] = r;
  ops[1] = (NdArray *)a;
  ops[2] = (NdArray *)b;
  NpIter it;
  iter_init(&it, nd, shape, 3, ops);
  for (int64_t i = 0; i < r->size; ++i, iter_next(&it)) elem_binop(op, cdt, odt, it.p[1], a->dtype, it.p[2], b->dtype, it.p[0]);
  return r;
}

static NdArray *nd_matmul(const NdArray *a, const NdArray *b, const char *name);

/* An operation of two values: the operands as arrays, the result a scalar when both are scalars. */
static void np_binary(int op, PV *dst, const PV *x, const PV *y) {
  NdArray *a = as_array(x, NULL), *b = as_array(y, NULL);
  set_result(dst, nd_binop(op, a, b, NULL));
}

void np_binop(int op, PV *dst, PV *x, PV *y) {
  int inplace = op >= 13;
  if (inplace) op -= 13;
  if (op == OP_MATMUL) {
    NdArray *a = as_array(x, NULL), *b = as_array(y, NULL);
    if (a->ndim == 0 || b->ndim == 0) {
      pyrt_raise("ValueError", "matmul: Input operand %d does not have enough dimensions (has 0, gufunc core with signature "
                               "(n?,k),(k,m?)->(n?,m?) requires 1)", a->ndim == 0 ? 0 : 1);
    }
    NdArray *r = nd_matmul(a, b, "matmul");
    if (inplace && x->tag == PV_NDARRAY) {
      nd_assign(ptr_of(x), r);
      *dst = *x;
      return;
    }
    set_result(dst, r);
    return;
  }
  if (inplace && x->tag == PV_NDARRAY) {
    NdArray *b = as_array(y, NULL);
    nd_binop(op, ptr_of(x), b, ptr_of(x));
    *dst = *x;
    return;
  }
  np_binary(op, dst, x, y);
}

void np_cmp(int op, PV *dst, PV *x, PV *y) {
  if ((op == 2 || op == 3) && ((!np_is_np(x) && py_scalar_dtype(x) < 0 && !pyrt_is_seq(x)) ||
                               (!np_is_np(y) && py_scalar_dtype(y) < 0 && !pyrt_is_seq(y)))) {
    /* == and != with a value that is no number (None, a str): numpy compares element-wise as objects, all unequal */
    const PV *arr = np_is_np(x) ? x : y;
    NdArray *a = as_array(arr, NULL);
    NdArray *r = nd_new(NPD_BOOL, a->ndim, a->shape);
    for (int64_t i = 0; i < r->size; ++i) r->data[i].i = op == 3;
    set_result(dst, r);
    return;
  }
  np_binary(OP_LT + op, dst, x, y);
}

/* Unary ufuncs. */
enum {
  U_NEG = 0, U_POS = 4, U_INVERT = 3, U_ABS = 10, U_SQRT, U_EXP, U_LOG, U_LOG2, U_LOG10, U_SIN, U_COS, U_TAN, U_ARCSIN,
  U_ARCCOS, U_ARCTAN, U_SINH, U_COSH, U_TANH, U_FLOOR, U_CEIL, U_TRUNC, U_RINT, U_SIGN, U_SQUARE, U_ISNAN, U_ISINF,
  U_ISFINITE, U_LNOT, U_EXPM1, U_LOG1P, U_CBRT, U_EXP2, U_RECIPROCAL, U_DEG2RAD, U_RAD2DEG, U_SIGNBIT
};

static const char *unary_name(int op) {
  static const char *const names[] = {"absolute", "sqrt", "exp", "log", "log2", "log10", "sin", "cos", "tan", "arcsin",
                                      "arccos", "arctan", "sinh", "cosh", "tanh", "floor", "ceil", "trunc", "rint", "sign",
                                      "square", "isnan", "isinf", "isfinite", "logical_not", "expm1", "log1p", "cbrt",
                                      "exp2", "reciprocal", "deg2rad", "rad2deg", "signbit"};
  if (op == U_NEG) return "negative";
  if (op == U_POS) return "positive";
  if (op == U_INVERT) return "invert";
  return names[op - U_ABS];
}

static NdArray *nd_unop(int op, const NdArray *a) {
  int dt = a->dtype, odt;
  switch (op) {
    case U_NEG:
      if (dt == NPD_BOOL) {
        pyrt_raise("TypeError", "The numpy boolean negative, the `-` operator, is not supported, use the `~` operator or "
                                "the logical_not function instead.");
      }
      odt = dt;
      break;
    case U_POS:
    case U_SIGN:
      if (dt == NPD_BOOL) {
        pyrt_raise("numpy._core._exceptions._UFuncNoLoopError",
                   "ufunc '%s' did not contain a loop with signature matching types <class 'numpy.dtypes.BoolDType'> -> "
                   "None",
                   unary_name(op));
      }
      odt = dt;
      break;
    case U_INVERT:
      if (dt == NPD_FLOAT) no_loop(OP_AND);   /* reported below with the right name */
      odt = dt;
      break;
    case U_ABS:
    case U_FLOOR:
    case U_CEIL:
    case U_TRUNC: odt = dt; break;
    case U_SQUARE:
    case U_RECIPROCAL:
      if (dt == NPD_BOOL) not_lowered("an int8 result (a ufunc of a bool array)");
      odt = dt;
      break;
    case U_ISNAN:
    case U_ISINF:
    case U_ISFINITE:
    case U_LNOT:
    case U_SIGNBIT: odt = NPD_BOOL; break;
    default:
      if (dt == NPD_BOOL) not_lowered("a float16 result (a ufunc of a bool array)");
      odt = NPD_FLOAT;
      break;
  }
  if (op == U_INVERT && dt == NPD_FLOAT) {
    pyrt_raise("TypeError",
               "ufunc 'invert' not supported for the input types, and the inputs could not be safely coerced to any "
               "supported types according to the casting rule ''safe''");
  }
  NdArray *r = nd_new(odt, a->ndim, a->shape);
  for (int64_t i = 0; i < a->size; ++i) {
    const NpCell *c = nd_cell(a, i);
    NpCell *o = &r->data[i];
    if (dt != NPD_FLOAT && (odt != NPD_FLOAT || op == U_NEG)) {
      int64_t x = c->i, y = 0;
      switch (op) {
        case U_NEG: y = (int64_t)(0 - (uint64_t)x); break;
        case U_POS:
        case U_FLOOR:
        case U_CEIL:
        case U_TRUNC: y = x; break;
        case U_INVERT: y = dt == NPD_BOOL ? !x : ~x; break;
        case U_ABS: y = x < 0 ? (int64_t)(0 - (uint64_t)x) : x; break;
        case U_SIGN: y = (x > 0) - (x < 0); break;
        case U_SQUARE: y = (int64_t)((uint64_t)x * (uint64_t)x); break;
        case U_RECIPROCAL: y = x == 1 ? 1 : x == -1 ? -1 : 0; break;
        case U_ISNAN:
        case U_ISINF:
        case U_SIGNBIT: y = op == U_SIGNBIT ? x < 0 : 0; break;
        case U_ISFINITE: y = 1; break;
        case U_LNOT: y = !x; break;
        default: break;
      }
      o->i = y;
      continue;
    }
    double x = cell_f(dt, c), y = 0;
    switch (op) {
      case U_NEG: y = -x; break;
      case U_POS: y = x; break;
      case U_ABS: y = fabs(x); break;
      case U_SQRT: y = sqrt(x); break;
      case U_EXP: y = exp(x); break;
      case U_LOG: y = log(x); break;
      case U_LOG2: y = log2(x); break;
      case U_LOG10: y = log10(x); break;
      case U_SIN: y = sin(x); break;
      case U_COS: y = cos(x); break;
      case U_TAN: y = tan(x); break;
      case U_ARCSIN: y = asin(x); break;
      case U_ARCCOS: y = acos(x); break;
      case U_ARCTAN: y = atan(x); break;
      case U_SINH: y = sinh(x); break;
      case U_COSH: y = cosh(x); break;
      case U_TANH: y = tanh(x); break;
      case U_FLOOR: y = floor(x); break;
      case U_CEIL: y = ceil(x); break;
      case U_TRUNC: y = trunc(x); break;
      case U_RINT: y = nearbyint(x); break;
      case U_SIGN: y = isnan(x) ? x : (x > 0) - (x < 0); break;
      case U_SQUARE: y = x * x; break;
      case U_RECIPROCAL: y = 1.0 / x; break;
      case U_EXPM1: y = expm1(x); break;
      case U_LOG1P: y = log1p(x); break;
      case U_CBRT: y = cbrt(x); break;
      case U_EXP2: y = exp2(x); break;
      case U_DEG2RAD: y = x * (3.141592653589793 / 180.0); break;
      case U_RAD2DEG: y = x * (180.0 / 3.141592653589793); break;
      case U_ISNAN: o->i = isnan(x) != 0; continue;
      case U_ISINF: o->i = isinf(x) != 0; continue;
      case U_ISFINITE: o->i = isfinite(x) != 0; continue;
      case U_LNOT: o->i = x == 0; continue;
      case U_SIGNBIT: o->i = signbit(x) != 0; continue;
      default: break;
    }
    o->f = y;
  }
  return r;
}

void np_unop(int op, PV *dst, PV *x) { set_result(dst, nd_unop(op, as_array(x, NULL))); }

int np_truth(const PV *v) {
  if (v->tag == PV_NPSCALAR) return v->b == NPD_FLOAT ? pv_float(v) != 0 : v->a != 0;
  const NdArray *a = ptr_of(v);
  if (a->size != 1) {
    if (a->size == 0) {
      pyrt_raise("ValueError", "The truth value of an empty array is ambiguous. Use `array.size > 0` to check that an "
                               "array is not empty.");
    }
    pyrt_raise("ValueError",
               "The truth value of an array with more than one element is ambiguous. Use a.any() or a.all()");
  }
  const NpCell *c = nd_cell(a, 0);
  return a->dtype == NPD_FLOAT ? c->f != 0 : c->i != 0;
}

/* ---- reductions ---- */

enum { R_SUM, R_PROD, R_MIN, R_MAX, R_ALL, R_ANY, R_ARGMIN, R_ARGMAX, R_COUNT };

static const char *reduce_name(int op) {
  static const char *const n[] = {"add", "multiply", "minimum", "maximum", "logical_and", "logical_or", "argmin", "argmax",
                                  "count_nonzero"};
  return n[op];
}

/* numpy's pairwise summation (the inner loop of add.reduce over floats, loops_utils.h pairwise_sum). */
static double pairwise_sum(const double *a, int64_t n) {
  if (n < 8) {
    double res = 0.;
    for (int64_t i = 0; i < n; ++i) res += a[i];
    return res;
  }
  if (n <= 128) {
    double r[8];
    for (int k = 0; k < 8; ++k) r[k] = a[k];
    int64_t i;
    for (i = 8; i < n - (n % 8); i += 8) {
      for (int k = 0; k < 8; ++k) r[k] += a[i + k];
    }
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
    for (; i < n; ++i) res += a[i];
    return res;
  }
  int64_t n2 = n / 2;
  n2 -= n2 % 8;
  return pairwise_sum(a, n2) + pairwise_sum(a + n2, n - n2);
}

static _Noreturn void axis_error(int64_t axis, int ndim) {
  pyrt_raise("numpy.exceptions.AxisError", "axis %lld is out of bounds for array of dimension %d", (long long)axis, ndim);
}

static int norm_axis(int64_t axis, int ndim) {
  if (axis < -ndim || axis >= ndim) axis_error(axis, ndim);
  return (int)(axis < 0 ? axis + ndim : axis);
}

/* The axes an `axis` argument names (None: all), as flags. */
static void parse_axes(const PV *axis, int ndim, int *red) {
  for (int k = 0; k < ndim; ++k) red[k] = !axis || axis->tag == PV_NONE;
  if (!axis || axis->tag == PV_NONE) return;
  if (axis->tag == PV_TUPLE || axis->tag == PV_LIST) {
    int64_t n = pyrt_seq_len(axis);
    for (int64_t i = 0; i < n; ++i) {
      PV x;
      pyrt_seq_item(axis, i, &x);
      int k = norm_axis(pyrt_index(&x), ndim);
      if (red[k]) pyrt_raise("ValueError", "duplicate value in 'axis'");
      red[k] = 1;
    }
    return;
  }
  red[norm_axis(pyrt_index(axis), ndim)] = 1;
}

/* Reduces a over the axes flagged in red, in numpy's order: the iteration runs over the axes sorted by stride (memory
 * order), and add over floats sums the inner run of reduced elements pairwise (as the ufunc's inner loop does); a
 * non-contiguous run goes through numpy's 8192-element buffer in blocks. */
static NdArray *nd_reduce(int op, const NdArray *a, const int *red, int keepdims, int outdt) {
  int nd = a->ndim;
  int64_t oshape[NP_MAXDIM];
  int ond = 0;
  for (int k = 0; k < nd; ++k) {
    if (!red[k]) oshape[ond++] = a->shape[k];
    else if (keepdims) oshape[ond++] = 1;
  }
  int64_t nred = 1;
  for (int k = 0; k < nd; ++k) {
    if (red[k]) nred *= a->shape[k];
  }
  if (nred == 0 && (op == R_MIN || op == R_MAX || op == R_ARGMIN || op == R_ARGMAX)) {
    if (op == R_ARGMIN || op == R_ARGMAX) {
      pyrt_raise("ValueError", "attempt to get %s of an empty sequence", op == R_ARGMIN ? "argmin" : "argmax");
    }
    pyrt_raise("ValueError", "zero-size array to reduction operation %s which has no identity", reduce_name(op));
  }
  NdArray *r = nd_new(outdt, ond, oshape);
  /* the axes in memory order (descending |stride|, stable), size-1 axes dropped; a negative stride runs backwards */
  int order[NP_MAXDIM], no = 0;
  for (int k = 0; k < nd; ++k) {
    if (a->shape[k] == 1) continue;
    int at = no++;
    while (at > 0 && llabs(a->strides[order[at - 1]]) < llabs(a->strides[k])) {
      order[at] = order[at - 1];
      --at;
    }
    order[at] = k;
  }
  /* coalesce adjacent axes (both reduced or both kept) that are contiguous with each other */
  int64_t gsize[NP_MAXDIM];
  int gred[NP_MAXDIM], ng = 0;
  for (int i = 0; i < no; ++i) {
    int k = order[i];
    int64_t st = llabs(a->strides[k]);
    if (ng && gred[ng - 1] == red[k] && i > 0 && llabs(a->strides[order[i - 1]]) == st * a->shape[k] &&
        (a->strides[order[i - 1]] < 0) == (a->strides[k] < 0)) {
      gsize[ng - 1] *= a->shape[k];
    } else {
      gsize[ng] = a->shape[k];
      gred[ng] = red[k];
      ++ng;
    }
  }
  int inner_red = ng > 0 && gred[ng - 1];
  int64_t run = 1, block = 0;
  int ntrail = 0;
  for (int g = ng - 1; g >= 0 && gred[g]; --g) {
    run *= gsize[g];
    ++ntrail;
  }
  if (ntrail > 1) {
    int64_t inner = gsize[ng - 1];
    block = inner <= 8192 ? (8192 / inner) * inner : 8192;
  }
  int rax[NP_MAXDIM], nrax = 0;
  for (int i = 0; i < no; ++i) {
    if (red[order[i]]) rax[nrax++] = order[i];
  }
  double *buf = pyrt_alloc((size_t)(nred ? nred : 1) * sizeof(double));
  int64_t kidx[NP_MAXDIM], ridx[NP_MAXDIM];
  for (int k = 0; k < nd; ++k) kidx[k] = 0;
  int64_t nout = 1;
  for (int k = 0; k < nd; ++k) {
    if (!red[k]) nout *= a->shape[k];
  }
  for (int64_t o = 0; o < nout; ++o) {
    /* the kept axes' index of output o (C order) */
    int64_t t = o;
    for (int k = nd - 1; k >= 0; --k) {
      if (red[k]) continue;
      kidx[k] = t % a->shape[k];
      t /= a->shape[k];
    }
    int64_t base = 0;
    for (int k = 0; k < nd; ++k) {
      if (!red[k]) base += kidx[k] * a->strides[k];
    }
    NpCell acc;
    int64_t best = 0;
    int have = 0;
    acc.i = 0;
    if (op == R_PROD) {
      if (outdt == NPD_FLOAT) acc.f = 1.0;
      else acc.i = 1;
    } else if (op == R_ALL) {
      acc.i = 1;
    } else if (outdt == NPD_FLOAT) {
      acc.f = 0.0;
    }
    for (int i = 0; i < nrax; ++i) ridx[i] = 0;
    for (int64_t e = 0; e < nred; ++e) {
      int64_t off = base;
      for (int i = 0; i < nrax; ++i) {
        int k = rax[i];
        int64_t ix = a->strides[k] < 0 ? a->shape[k] - 1 - ridx[i] : ridx[i];
        off += ix * a->strides[k];
      }
      const NpCell *c = a->data + off;
      if (op == R_SUM && outdt == NPD_FLOAT) {
        buf[e] = cell_f(a->dtype, c);
      } else if (op == R_ARGMIN || op == R_ARGMAX) {
        /* the index along the one reduced axis (or the flat C index), in C order of the reduced axes */
        int64_t ci = 0;
        for (int k = 0; k < nd; ++k) {
          if (!red[k]) continue;
          int64_t ix = 0;
          for (int i = 0; i < nrax; ++i) {
            if (rax[i] == k) ix = a->strides[k] < 0 ? a->shape[k] - 1 - ridx[i] : ridx[i];
          }
          ci = ci * a->shape[k] + ix;
        }
        int better;
        if (a->dtype == NPD_FLOAT) {
          /* the first NaN wins, else the first extreme value, by the index (the walk may be in memory order) */
          double x = c->f, y = have ? acc.f : 0;
          if (!have) better = 1;
          else if (isnan(x)) better = !isnan(y) || ci < best;
          else if (isnan(y)) better = 0;
          else better = op == R_ARGMIN ? (x < y || (x == y && ci < best)) : (x > y || (x == y && ci < best));
          if (better) acc.f = x;
        } else {
          int64_t x = c->i, y = acc.i;
          better = !have || (op == R_ARGMIN ? (x < y || (x == y && ci < best)) : (x > y || (x == y && ci < best)));
          if (better) acc.i = x;
        }
        if (better) best = ci;
        have = 1;
      } else if (outdt == NPD_FLOAT) {
        double x = cell_f(a->dtype, c);
        switch (op) {
          case R_SUM: acc.f += x; break;
          case R_PROD: acc.f *= x; break;
          case R_MIN:
            if (!have || x < acc.f || isnan(x)) {
              if (!(have && isnan(acc.f))) acc.f = x;
            }
            break;
          case R_MAX:
            if (!have || x > acc.f || isnan(x)) {
              if (!(have && isnan(acc.f))) acc.f = x;
            }
            break;
          default: break;
        }
        have = 1;
      } else {
        int64_t x = cell_i(a->dtype, c);
        if (a->dtype == NPD_FLOAT && (op == R_ALL || op == R_ANY || op == R_COUNT)) x = c->f != 0;
        switch (op) {
          case R_SUM: acc.i = (int64_t)((uint64_t)acc.i + (uint64_t)x); break;
          case R_PROD: acc.i = (int64_t)((uint64_t)acc.i * (uint64_t)x); break;
          case R_MIN:
            if (!have || x < acc.i) acc.i = x;
            break;
          case R_MAX:
            if (!have || x > acc.i) acc.i = x;
            break;
          case R_ALL: acc.i = acc.i && x; break;
          case R_ANY: acc.i = acc.i || x; break;
          case R_COUNT: acc.i += x != 0; break;
          default: break;
        }
        have = 1;
      }
      for (int i = nrax - 1; i >= 0; --i) {
        if (++ridx[i] < a->shape[rax[i]]) break;
        ridx[i] = 0;
      }
    }
    if (op == R_SUM && outdt == NPD_FLOAT) {
      if (!inner_red) {
        for (int64_t e = 0; e < nred; ++e) acc.f += buf[e];
      } else if (!block) {
        for (int64_t c0 = 0; c0 < nred; c0 += run) acc.f += pairwise_sum(buf + c0, run);
      } else {
        for (int64_t c0 = 0; c0 < nred; c0 += run) {
          for (int64_t c = c0; c < c0 + run; c += block) acc.f += pairwise_sum(buf + c, c0 + run - c < block ? c0 + run - c : block);
        }
      }
    }
    if (op == R_ARGMIN || op == R_ARGMAX) acc.i = best;
    r->data[o] = acc;
  }
  free(buf);
  return r;
}

static int sum_dtype(int dt) { return dt == NPD_FLOAT ? NPD_FLOAT : NPD_INT; }

/* The number of elements the axes in red cover. */
static int64_t reduced_count(const NdArray *a, const int *red) {
  int64_t n = 1;
  for (int k = 0; k < a->ndim; ++k) {
    if (red[k]) n *= a->shape[k];
  }
  return n;
}

static NdArray *nd_divide_scalar(NdArray *r, double d) {
  for (int64_t i = 0; i < r->size; ++i) r->data[i].f = r->data[i].f / d;
  return r;
}

static NdArray *nd_mean(const NdArray *a, const int *red, int keepdims) {
  NdArray *s = nd_reduce(R_SUM, a, red, keepdims, NPD_FLOAT);
  return nd_divide_scalar(s, (double)reduced_count(a, red));
}

/* np.var as numpy's _var computes it: the mean with keepdims, the deviations, their squares, their sum over the count. */
static NdArray *nd_var(const NdArray *a, const int *red, int keepdims, int64_t ddof, int take_sqrt) {
  NdArray *m = nd_mean(a, red, 1);
  NdArray *x = nd_binop(OP_SUB, a, m, NULL);
  if (x->dtype != NPD_FLOAT) x = nd_astype(x, NPD_FLOAT);
  for (int64_t i = 0; i < x->size; ++i) x->data[i].f = x->data[i].f * x->data[i].f;
  NdArray *s = nd_reduce(R_SUM, x, red, keepdims, NPD_FLOAT);
  int64_t n = reduced_count(a, red) - ddof;
  nd_divide_scalar(s, (double)(n > 0 ? n : 0));
  if (take_sqrt) {
    for (int64_t i = 0; i < s->size; ++i) s->data[i].f = sqrt(s->data[i].f);
  }
  return s;
}

static NdArray *nd_cumulate(int op, const NdArray *a, const PV *axis) {
  const NdArray *src = a;
  int ax;
  if (!axis || axis->tag == PV_NONE) {
    int64_t n = a->size;
    NdArray *flat = nd_copy(a);
    flat->ndim = 1;
    flat->shape[0] = n;
    flat->strides[0] = 1;
    src = flat;
    ax = 0;
  } else {
    ax = norm_axis(pyrt_index(axis), a->ndim);
  }
  int dt = src->dtype == NPD_FLOAT ? NPD_FLOAT : NPD_INT;
  NdArray *r = nd_new(dt, src->ndim, src->shape);
  for (int64_t i = 0; i < r->size; ++i) {
    /* walk the index of r in C order; along ax accumulate from the previous element */
    int64_t t = i, pos = 0;
    for (int k = src->ndim - 1; k >= 0; --k) {
      int64_t ix = t % src->shape[k];
      t /= src->shape[k];
      if (k == ax) pos = ix;
    }
    const NpCell *c = nd_cell(src, i);
    NpCell *o = &r->data[i];
    if (pos == 0) {
      cell_store(dt, o, src->dtype, c);
      continue;
    }
    const NpCell *prev = &r->data[i - r->strides[ax]];
    if (dt == NPD_FLOAT) o->f = op == R_SUM ? prev->f + cell_f(src->dtype, c) : prev->f * cell_f(src->dtype, c);
    else o->i = op == R_SUM ? (int64_t)((uint64_t)prev->i + (uint64_t)c->i) : (int64_t)((uint64_t)prev->i * (uint64_t)c->i);
  }
  return r;
}

/* ---- indexing ---- */

enum { I_INT, I_SLICE, I_NEW, I_ELL, I_MASK, I_TAKE };

typedef struct Idx {
  int kind;
  int64_t i;
  PV slice;
  NdArray *arr;
} Idx;

static _Noreturn void bad_index(void) {
  pyrt_raise("IndexError", "only integers, slices (`:`), ellipsis (`...`), numpy.newaxis (`None`) and integer or boolean "
                           "arrays are valid indices");
}

static void parse_item(const PV *k, Idx *it) {
  switch (k->tag) {
    case PV_INT:
      it->kind = I_INT;
      it->i = k->a;
      return;
    case PV_NPSCALAR:
      if (k->b != NPD_INT) bad_index();
      it->kind = I_INT;
      it->i = k->a;
      return;
    case PV_SLICE:
      it->kind = I_SLICE;
      it->slice = *k;
      return;
    case PV_NONE: it->kind = I_NEW; return;
    case PV_ELLIPSIS: it->kind = I_ELL; return;
    case PV_LIST:
    case PV_TUPLE:
    case PV_NDARRAY: {
      NdArray *a = k->tag == PV_NDARRAY ? ptr_of(k) : array_from(k, -1);
      if (a->size == 0 && k->tag != PV_NDARRAY) a = nd_astype(a, NPD_INT);
      if (a->dtype == NPD_FLOAT) bad_index();
      if (a->dtype == NPD_BOOL && a->ndim == 0) not_lowered("a 0-d boolean index");
      it->kind = a->dtype == NPD_BOOL ? I_MASK : I_TAKE;
      it->arr = a;
      return;
    }
    case PV_BOOL: not_lowered("a bool (a 0-d boolean index)");
    default: bad_index();
  }
}

/* The result of an index: the view of the basic part, and the advanced index (a mask or an integer array) applied to it
 * at view axis adv_axis (adv < 0: none). */
typedef struct Indexed {
  NdArray *view;
  int adv;   /* the item's kind, or -1 */
  int adv_axis;
  NdArray *arr;
} Indexed;

static Indexed do_index(const NdArray *a, const PV *key) {
  Idx items[NP_MAXDIM + 1];
  int n = 0;
  if (key->tag == PV_TUPLE) {
    const PyTuple *t = ptr_of(key);
    if (t->len > NP_MAXDIM) pyrt_raise("IndexError", "too many indices for array");
    for (int64_t i = 0; i < t->len; ++i) parse_item(&t->items[i], &items[n++]);
  } else {
    parse_item(key, &items[n++]);
  }
  int used = 0, nell = 0, nadv = 0;
  for (int k = 0; k < n; ++k) {
    if (items[k].kind == I_INT || items[k].kind == I_SLICE || items[k].kind == I_TAKE) ++used;
    else if (items[k].kind == I_MASK) used += items[k].arr->ndim;
    else if (items[k].kind == I_ELL) ++nell;
    if (items[k].kind == I_MASK || items[k].kind == I_TAKE) ++nadv;
  }
  if (nell > 1) pyrt_raise("IndexError", "an index can only have a single ellipsis ('...')");
  if (used > a->ndim) {
    pyrt_raise("IndexError", "too many indices for array: array is %d-dimensional, but %d were indexed", a->ndim, used);
  }
  if (nadv > 1) not_lowered("more than one integer or boolean array in an index");
  if (nadv == 1) {
    /* an int beside the array index with a slice between them moves the result's axes in numpy: not lowered */
    int adv = -1;
    for (int k = 0; k < n; ++k) {
      if (items[k].kind == I_MASK || items[k].kind == I_TAKE) adv = k;
    }
    for (int k = 0; k < n; ++k) {
      if (items[k].kind != I_INT) continue;
      int lo = k < adv ? k : adv, hi = k < adv ? adv : k;
      for (int j = lo + 1; j < hi; ++j) {
        if (items[j].kind != I_INT) not_lowered("an integer and an array index separated by a slice");
      }
    }
  }
  NdArray *v = nd_view(a);
  v->ndim = 0;
  int src = 0;
  Indexed r;
  r.adv = -1;
  r.adv_axis = 0;
  r.arr = NULL;
  for (int k = 0; k < n; ++k) {
    Idx *it = &items[k];
    switch (it->kind) {
      case I_INT: {
        int64_t len = a->shape[src], i = it->i;
        if (i < -len || i >= len) {
          pyrt_raise("IndexError", "index %lld is out of bounds for axis %d with size %lld", (long long)it->i, src,
                     (long long)len);
        }
        if (i < 0) i += len;
        v->data += i * a->strides[src];
        ++src;
        break;
      }
      case I_SLICE: {
        int64_t start, step, count;
        pyrt_slice_indices(&it->slice, a->shape[src], &start, &step, &count);
        if (count > 0) v->data += start * a->strides[src];
        v->shape[v->ndim] = count;
        v->strides[v->ndim] = a->strides[src] * step;
        ++v->ndim;
        ++src;
        break;
      }
      case I_NEW:
        if (v->ndim >= NP_MAXDIM) pyrt_raise("IndexError", "too many dimensions");
        v->shape[v->ndim] = 1;
        v->strides[v->ndim] = 0;
        ++v->ndim;
        break;
      case I_ELL: {
        int fill = a->ndim - used;
        for (int j = 0; j < fill; ++j) {
          v->shape[v->ndim] = a->shape[src];
          v->strides[v->ndim] = a->strides[src];
          ++v->ndim;
          ++src;
        }
        break;
      }
      case I_MASK:
      case I_TAKE: {
        int span = it->kind == I_MASK ? it->arr->ndim : 1;
        r.adv = it->kind;
        r.adv_axis = v->ndim;
        r.arr = it->arr;
        for (int j = 0; j < span; ++j) {
          v->shape[v->ndim] = a->shape[src];
          v->strides[v->ndim] = a->strides[src];
          ++v->ndim;
          ++src;
        }
        break;
      }
    }
  }
  while (src < a->ndim) {
    v->shape[v->ndim] = a->shape[src];
    v->strides[v->ndim] = a->strides[src];
    ++v->ndim;
    ++src;
  }
  nd_fix_size(v);
  r.view = v;
  return r;
}

/* The advanced part of an index: the result's shape, and the cell offset of each of its elements in the view. */
static int64_t *advanced_offsets(const Indexed *ix, int *ndim, int64_t *shape) {
  const NdArray *v = ix->view, *ar = ix->arr;
  int p = ix->adv_axis;
  int span = ix->adv == I_MASK ? ar->ndim : 1;
  /* the offsets of the middle part */
  int64_t nmid = 0, *mid;
  int midnd;
  int64_t midshape[NP_MAXDIM];
  if (ix->adv == I_MASK) {
    for (int j = 0; j < span; ++j) {
      if (ar->shape[j] != v->shape[p + j]) {
        pyrt_raise("IndexError",
                   "boolean index did not match indexed array along axis %d; size of axis is %lld but size of "
                   "corresponding boolean axis is %lld",
                   p + j, (long long)v->shape[p + j], (long long)ar->shape[j]);
      }
    }
    mid = pyrt_alloc((size_t)(ar->size ? ar->size : 1) * sizeof(int64_t));
    for (int64_t i = 0; i < ar->size; ++i) {
      if (!nd_cell(ar, i)->i) continue;
      int64_t t = i, off = 0;
      for (int j = span - 1; j >= 0; --j) {
        off += (t % ar->shape[j]) * v->strides[p + j];
        t /= ar->shape[j];
      }
      mid[nmid++] = off;
    }
    midnd = 1;
    midshape[0] = nmid;
  } else {
    nmid = ar->size;
    mid = pyrt_alloc((size_t)(nmid ? nmid : 1) * sizeof(int64_t));
    int64_t len = v->shape[p];
    for (int64_t i = 0; i < nmid; ++i) {
      int64_t x = nd_cell(ar, i)->i;
      if (x < -len || x >= len) {
        pyrt_raise("IndexError", "index %lld is out of bounds for axis %d with size %lld", (long long)x, p, (long long)len);
      }
      mid[i] = (x < 0 ? x + len : x) * v->strides[p];
    }
    midnd = ar->ndim;
    for (int j = 0; j < ar->ndim; ++j) midshape[j] = ar->shape[j];
  }
  int nd = 0;
  for (int j = 0; j < p; ++j) shape[nd++] = v->shape[j];
  for (int j = 0; j < midnd; ++j) shape[nd++] = midshape[j];
  for (int j = p + span; j < v->ndim; ++j) shape[nd++] = v->shape[j];
  if (nd > NP_MAXDIM) pyrt_raise("IndexError", "too many dimensions");
  *ndim = nd;
  int64_t total = 1;
  for (int j = 0; j < nd; ++j) total *= shape[j];
  int64_t *offs = pyrt_alloc((size_t)(total ? total : 1) * sizeof(int64_t));
  int64_t npost = 1;
  for (int j = p + span; j < v->ndim; ++j) npost *= v->shape[j];
  for (int64_t e = 0; e < total; ++e) {
    int64_t t = e, off = 0;
    for (int j = v->ndim - 1; j >= p + span; --j) {
      off += (t % v->shape[j]) * v->strides[j];
      t /= v->shape[j];
    }
    off += mid[t % (nmid ? nmid : 1)];
    t /= nmid ? nmid : 1;
    for (int j = p - 1; j >= 0; --j) {
      off += (t % v->shape[j]) * v->strides[j];
      t /= v->shape[j];
    }
    offs[e] = off;
  }
  (void)npost;
  return offs;
}

void np_getitem(PV *dst, const PV *obj, const PV *key) {
  if (obj->tag == PV_NPSCALAR) pyrt_raise("IndexError", "invalid index to scalar variable.");
  const NdArray *a = ptr_of(obj);
  Indexed ix = do_index(a, key);
  if (ix.adv < 0) {
    if (ix.view->ndim == 0) set_scalar(dst, a->dtype, ix.view->data[0]);
    else set_nd(dst, ix.view);
    return;
  }
  int nd;
  int64_t shape[NP_MAXDIM];
  int64_t *offs = advanced_offsets(&ix, &nd, shape);
  NdArray *r = nd_new(a->dtype, nd, shape);
  for (int64_t e = 0; e < r->size; ++e) r->data[e] = ix.view->data[offs[e]];
  free(offs);
  set_nd(dst, r);
}

void np_setitem(const PV *obj, const PV *key, const PV *value) {
  NdArray *a = ptr_of(obj);
  Indexed ix = do_index(a, key);
  NdArray *val = as_array(value, NULL);
  if (ix.adv < 0) {
    nd_assign(ix.view, val);
    return;
  }
  int nd;
  int64_t shape[NP_MAXDIM];
  int64_t *offs = advanced_offsets(&ix, &nd, shape);
  /* the value broadcast to the result's shape, element by element in C order */
  NdArray *target = nd_new(a->dtype, nd, shape);
  nd_assign(target, val);
  for (int64_t e = 0; e < target->size; ++e) ix.view->data[offs[e]] = target->data[e];
  free(offs);
}

int64_t np_len(const PV *v) {
  if (v->tag == PV_NPSCALAR) return -1;
  const NdArray *a = ptr_of(v);
  return a->ndim == 0 ? -1 : a->shape[0];
}

void np_item(const PV *v, int64_t i, PV *dst) {
  const NdArray *a = ptr_of(v);
  NdArray *s = nd_view(a);
  s->data += i * a->strides[0];
  s->ndim = a->ndim - 1;
  for (int k = 0; k < s->ndim; ++k) {
    s->shape[k] = a->shape[k + 1];
    s->strides[k] = a->strides[k + 1];
  }
  nd_fix_size(s);
  if (s->ndim == 0) set_scalar(dst, a->dtype, s->data[0]);
  else set_nd(dst, s);
}

/* ---- shapes ---- */

/* A shape argument: an int or a sequence of ints. */
static int parse_shape(const PV *v, int64_t *shape) {
  if (pyrt_is_seq(v)) {
    int64_t n = pyrt_seq_len(v);
    if (n > NP_MAXDIM) pyrt_raise("ValueError", "maximum supported dimension for an ndarray is currently %d, found %lld", NP_MAXDIM, (long long)n);
    for (int64_t i = 0; i < n; ++i) {
      PV x;
      pyrt_seq_item(v, i, &x);
      shape[i] = pyrt_index(&x);
    }
    return (int)n;
  }
  shape[0] = pyrt_index(v);
  return 1;
}

static NdArray *nd_reshape(const NdArray *a, int nd, int64_t *shape) {
  int unknown = -1;
  int64_t known = 1;
  for (int k = 0; k < nd; ++k) {
    if (shape[k] < 0) {
      if (shape[k] != -1) pyrt_raise("ValueError", "negative dimensions not allowed");
      if (unknown >= 0) pyrt_raise("ValueError", "can only specify one unknown dimension");
      unknown = k;
    } else {
      known *= shape[k];
    }
  }
  if (unknown >= 0 && known != 0 && a->size % known == 0) shape[unknown] = a->size / known;
  int64_t total = 1;
  for (int k = 0; k < nd; ++k) total *= shape[k];
  if (total != a->size || (unknown >= 0 && known == 0)) {
    Sb b = {0};
    shape_text(&b, nd, shape, 0);
    pyrt_raise("ValueError", "cannot reshape array of size %lld into shape %s", (long long)a->size, b.p);
  }
  NdArray *c = nd_contig(a);
  NdArray *r = nd_view(c);
  r->ndim = nd;
  int64_t st = 1;
  for (int k = nd - 1; k >= 0; --k) {
    r->shape[k] = shape[k];
    r->strides[k] = st;
    st *= shape[k] ? shape[k] : 1;
  }
  nd_fix_size(r);
  return r;
}

static NdArray *nd_ravel(const NdArray *a) {
  int64_t n = a->size;
  return nd_reshape(a, 1, &n);
}

static NdArray *nd_transpose(const NdArray *a, const int *perm) {
  NdArray *r = nd_view(a);
  for (int k = 0; k < a->ndim; ++k) {
    r->shape[k] = a->shape[perm[k]];
    r->strides[k] = a->strides[perm[k]];
  }
  return r;
}

static NdArray *nd_T(const NdArray *a) {
  int perm[NP_MAXDIM];
  for (int k = 0; k < a->ndim; ++k) perm[k] = a->ndim - 1 - k;
  return nd_transpose(a, perm);
}

static NdArray *nd_transpose_axes(const NdArray *a, const PV *axes) {
  if (!axes || axes->tag == PV_NONE) return nd_T(a);
  int64_t ax[NP_MAXDIM];
  int n = parse_shape(axes, ax);
  if (n != a->ndim) pyrt_raise("ValueError", "axes don't match array");
  int perm[NP_MAXDIM], seen[NP_MAXDIM] = {0};
  for (int k = 0; k < n; ++k) {
    perm[k] = norm_axis(ax[k], a->ndim);
    if (seen[perm[k]]++) pyrt_raise("ValueError", "repeated axis in transpose");
  }
  return nd_transpose(a, perm);
}

static NdArray *nd_expand(const NdArray *a, int64_t axis) {
  int ax = norm_axis(axis, a->ndim + 1);
  NdArray *r = nd_view(a);
  r->ndim = a->ndim + 1;
  for (int k = 0, j = 0; k < r->ndim; ++k) {
    if (k == ax) {
      r->shape[k] = 1;
      r->strides[k] = 0;
    } else {
      r->shape[k] = a->shape[j];
      r->strides[k] = a->strides[j];
      ++j;
    }
  }
  return r;
}

static NdArray *nd_squeeze(const NdArray *a, const PV *axis) {
  int red[NP_MAXDIM];
  if (!axis || axis->tag == PV_NONE) {
    for (int k = 0; k < a->ndim; ++k) red[k] = a->shape[k] == 1;
  } else {
    parse_axes(axis, a->ndim, red);
    for (int k = 0; k < a->ndim; ++k) {
      if (red[k] && a->shape[k] != 1) pyrt_raise("ValueError", "cannot select an axis to squeeze out which has size not equal to one");
    }
  }
  NdArray *r = nd_view(a);
  r->ndim = 0;
  for (int k = 0; k < a->ndim; ++k) {
    if (red[k]) continue;
    r->shape[r->ndim] = a->shape[k];
    r->strides[r->ndim] = a->strides[k];
    ++r->ndim;
  }
  return r;
}

static NdArray *nd_flip(const NdArray *a, const PV *axis) {
  int red[NP_MAXDIM];
  parse_axes(axis, a->ndim, red);
  NdArray *r = nd_view(a);
  for (int k = 0; k < a->ndim; ++k) {
    if (!red[k] || a->shape[k] == 0) continue;
    r->data += (a->shape[k] - 1) * a->strides[k];
    r->strides[k] = -a->strides[k];
  }
  return r;
}

/* The arrays of a sequence argument (np.concatenate's first). */
static NdArray **seq_arrays(const PV *seq, int64_t *n) {
  if (!pyrt_is_seq(seq) && seq->tag != PV_NDARRAY) {
    pyrt_raise("TypeError", "The first input argument needs to be a sequence");
  }
  *n = pyrt_seq_len(seq);
  NdArray **arrs = pyrt_alloc((size_t)(*n ? *n : 1) * sizeof(NdArray *));
  for (int64_t i = 0; i < *n; ++i) {
    PV x;
    pyrt_seq_item(seq, i, &x);
    arrs[i] = as_array(&x, NULL);
  }
  return arrs;
}

static NdArray *nd_concat(NdArray **arrs, int64_t n, const PV *axis) {
  if (n == 0) pyrt_raise("ValueError", "need at least one array to concatenate");
  if (axis && axis->tag == PV_NONE) {
    for (int64_t i = 0; i < n; ++i) arrs[i] = nd_ravel(arrs[i]);
    axis = NULL;
  }
  int nd = arrs[0]->ndim;
  if (nd == 0) pyrt_raise("ValueError", "zero-dimensional arrays cannot be concatenated");
  int ax = axis ? norm_axis(pyrt_index(axis), nd) : 0;
  int dt = NPD_BOOL;
  int64_t shape[NP_MAXDIM];
  for (int k = 0; k < nd; ++k) shape[k] = arrs[0]->shape[k];
  shape[ax] = 0;
  for (int64_t i = 0; i < n; ++i) {
    const NdArray *a = arrs[i];
    if (a->ndim != nd) {
      pyrt_raise("ValueError",
                 "all the input arrays must have same number of dimensions, but the array at index 0 has %d dimension(s) "
                 "and the array at index %lld has %d dimension(s)",
                 nd, (long long)i, a->ndim);
    }
    for (int k = 0; k < nd; ++k) {
      if (k != ax && a->shape[k] != arrs[0]->shape[k]) {
        pyrt_raise("ValueError",
                   "all the input array dimensions except for the concatenation axis must match exactly, but along "
                   "dimension %d, the array at index 0 has size %lld and the array at index %lld has size %lld",
                   k, (long long)arrs[0]->shape[k], (long long)i, (long long)a->shape[k]);
      }
    }
    shape[ax] += a->shape[ax];
    if (a->dtype > dt) dt = a->dtype;
  }
  NdArray *r = nd_new(dt, nd, shape);
  int64_t at = 0;
  for (int64_t i = 0; i < n; ++i) {
    NdArray *part = nd_view(r);
    part->data += at * r->strides[ax];
    part->shape[ax] = arrs[i]->shape[ax];
    nd_fix_size(part);
    nd_assign(part, arrs[i]);
    at += arrs[i]->shape[ax];
  }
  return r;
}

static NdArray *nd_stack(NdArray **arrs, int64_t n, const PV *axis) {
  if (n == 0) pyrt_raise("ValueError", "need at least one array to stack");
  for (int64_t i = 1; i < n; ++i) {
    int same = arrs[i]->ndim == arrs[0]->ndim;
    for (int k = 0; same && k < arrs[0]->ndim; ++k) same = arrs[i]->shape[k] == arrs[0]->shape[k];
    if (!same) pyrt_raise("ValueError", "all input arrays must have the same shape");
  }
  int64_t ax = axis ? pyrt_index(axis) : 0;
  ax = norm_axis(ax, arrs[0]->ndim + 1);
  for (int64_t i = 0; i < n; ++i) arrs[i] = nd_expand(arrs[i], ax);
  PV axv;
  set_int(&axv, ax);
  return nd_concat(arrs, n, &axv);
}

static NdArray *atleast(NdArray *a, int nd) {
  if (a->ndim >= nd) return a;
  if (nd == 1) return nd_expand(a, 0);
  if (a->ndim == 0) return nd_expand(nd_expand(a, 0), 0);
  return nd_expand(a, 0);
}

/* ---- products and linear algebra ---- */

static NdArray *nd_matmul(const NdArray *a, const NdArray *b, const char *name) {
  int a1 = a->ndim == 1, b1 = b->ndim == 1;
  NdArray *A = a1 ? nd_expand(a, 0) : (NdArray *)a, *B = b1 ? nd_expand(b, 1) : (NdArray *)b;
  int64_t n = A->shape[A->ndim - 2], k = A->shape[A->ndim - 1], k2 = B->shape[B->ndim - 2], m = B->shape[B->ndim - 1];
  if (k != k2) {
    pyrt_raise("ValueError",
               "%s: Input operand 1 has a mismatch in its core dimension 0, with gufunc signature (n?,k),(k,m?)->(n?,m?) "
               "(size %lld is different from %lld)",
               name, (long long)k2, (long long)k);
  }
  /* the batch axes broadcast */
  NdArray ba = *A, bb = *B;
  ba.ndim = A->ndim - 2;
  bb.ndim = B->ndim - 2;
  nd_fix_size(&ba);
  nd_fix_size(&bb);
  NdArray *bops[2] = {&ba, &bb};
  int64_t shape[NP_MAXDIM];
  int nb = broadcast_shape(2, bops, shape);
  int64_t sta[NP_MAXDIM], stb[NP_MAXDIM];
  broadcast_strides(&ba, nb, shape, sta);
  broadcast_strides(&bb, nb, shape, stb);
  int dt = a->dtype > b->dtype ? a->dtype : b->dtype;
  int64_t oshape[NP_MAXDIM];
  int ond = 0;
  for (int d = 0; d < nb; ++d) oshape[ond++] = shape[d];
  if (!a1) oshape[ond++] = n;
  if (!b1) oshape[ond++] = m;
  NdArray *r = nd_new(dt, ond, oshape);
  int64_t nbatch = 1;
  for (int d = 0; d < nb; ++d) nbatch *= shape[d];
  int64_t sa0 = A->strides[A->ndim - 2], sa1 = A->strides[A->ndim - 1], sb0 = B->strides[B->ndim - 2],
          sb1 = B->strides[B->ndim - 1];
  NpCell *out = r->data;
  for (int64_t bi = 0; bi < nbatch; ++bi) {
    int64_t t = bi, oa = 0, ob = 0;
    for (int d = nb - 1; d >= 0; --d) {
      int64_t ix = t % shape[d];
      t /= shape[d];
      oa += ix * sta[d];
      ob += ix * stb[d];
    }
    for (int64_t i = 0; i < n; ++i) {
      for (int64_t j = 0; j < m; ++j) {
        NpCell acc;
        if (dt == NPD_FLOAT) {
          double s = 0;
          for (int64_t p = 0; p < k; ++p) {
            s += cell_f(A->dtype, A->data + oa + i * sa0 + p * sa1) * cell_f(B->dtype, B->data + ob + p * sb0 + j * sb1);
          }
          acc.f = s;
        } else if (dt == NPD_INT) {
          uint64_t s = 0;
          for (int64_t p = 0; p < k; ++p) {
            s += (uint64_t)A->data[oa + i * sa0 + p * sa1].i * (uint64_t)B->data[ob + p * sb0 + j * sb1].i;
          }
          acc.i = (int64_t)s;
        } else {
          int64_t s = 0;
          for (int64_t p = 0; p < k && !s; ++p) s = A->data[oa + i * sa0 + p * sa1].i && B->data[ob + p * sb0 + j * sb1].i;
          acc.i = s;
        }
        *out++ = acc;
      }
    }
  }
  return r;
}

static NdArray *nd_dot(const NdArray *a, const NdArray *b) {
  if (a->ndim == 0 || b->ndim == 0) return nd_binop(OP_MUL, a, b, NULL);
  if (a->ndim > 2 || b->ndim > 2) not_lowered("np.dot of arrays of more than 2 dimensions");
  int64_t ka = a->shape[a->ndim - 1], kb = b->shape[b->ndim == 1 ? 0 : b->ndim - 2];
  if (ka != kb) {
    Sb s1 = {0}, s2 = {0};
    shape_text(&s1, a->ndim, a->shape, 0);
    shape_text(&s2, b->ndim, b->shape, 0);
    pyrt_raise("ValueError", "shapes %s and %s not aligned: %lld (dim %d) != %lld (dim %d)", s1.p, s2.p, (long long)ka,
               a->ndim - 1, (long long)kb, b->ndim == 1 ? 0 : b->ndim - 2);
  }
  return nd_matmul(a, b, "matmul");
}

/* A square float64 matrix, C-contiguous, for the LAPACK-style routines. */
static NdArray *square_matrix(const PV *v) {
  NdArray *a = as_array(v, NULL);
  if (a->ndim < 2) {
    pyrt_raise("numpy.linalg.LinAlgError", "%d-dimensional array given. Array must be at least two-dimensional", a->ndim);
  }
  if (a->ndim > 2) not_lowered("a stack of matrices in numpy.linalg");
  if (a->shape[0] != a->shape[1]) pyrt_raise("numpy.linalg.LinAlgError", "Last 2 dimensions of the array must be square");
  return nd_astype(a, NPD_FLOAT);
}

/* LU factorization with partial pivoting, in LAPACK's dgetf2 order (column by column, the column below the pivot scaled by
 * the pivot's reciprocal, then the rank-1 update). Returns the first zero pivot's index + 1, or 0. */
static int64_t lu_factor(double *A, int64_t n, int64_t *piv) {
  int64_t info = 0;
  const double sfmin = 2.2250738585072014e-308;
  for (int64_t j = 0; j < n; ++j) {
    int64_t p = j;
    double best = fabs(A[j * n + j]);
    for (int64_t i = j + 1; i < n; ++i) {
      if (fabs(A[i * n + j]) > best) {
        best = fabs(A[i * n + j]);
        p = i;
      }
    }
    piv[j] = p;
    if (A[p * n + j] != 0) {
      if (p != j) {
        for (int64_t k = 0; k < n; ++k) {
          double t = A[j * n + k];
          A[j * n + k] = A[p * n + k];
          A[p * n + k] = t;
        }
      }
      if (fabs(A[j * n + j]) >= sfmin) {
        double r = 1.0 / A[j * n + j];
        for (int64_t i = j + 1; i < n; ++i) A[i * n + j] *= r;
      } else {
        for (int64_t i = j + 1; i < n; ++i) A[i * n + j] /= A[j * n + j];
      }
    } else if (!info) {
      info = j + 1;
    }
    for (int64_t i = j + 1; i < n; ++i) {
      for (int64_t k = j + 1; k < n; ++k) A[i * n + k] -= A[i * n + j] * A[j * n + k];
    }
  }
  return info;
}

/* dgesv: solves A X = B for X (B is n x m, C order) in place, as LAPACK's dgetrs after dgetrf. */
static void lu_solve(double *A, int64_t n, double *B, int64_t m) {
  int64_t *piv = pyrt_alloc((size_t)(n ? n : 1) * sizeof(int64_t));
  if (lu_factor(A, n, piv)) pyrt_raise("numpy.linalg.LinAlgError", "Singular matrix");
  for (int64_t j = 0; j < n; ++j) {
    if (piv[j] == j) continue;
    for (int64_t c = 0; c < m; ++c) {
      double t = B[j * m + c];
      B[j * m + c] = B[piv[j] * m + c];
      B[piv[j] * m + c] = t;
    }
  }
  for (int64_t c = 0; c < m; ++c) {
    for (int64_t k = 0; k < n; ++k) {
      double bk = B[k * m + c];
      if (bk != 0) {
        for (int64_t i = k + 1; i < n; ++i) B[i * m + c] -= bk * A[i * n + k];
      }
    }
    for (int64_t k = n - 1; k >= 0; --k) {
      if (B[k * m + c] != 0) {
        B[k * m + c] /= A[k * n + k];
        double bk = B[k * m + c];
        for (int64_t i = 0; i < k; ++i) B[i * m + c] -= bk * A[i * n + k];
      }
    }
  }
  free(piv);
}

static void linalg_det(PV *dst, const PV *v) {
  NdArray *a = square_matrix(v);
  int64_t n = a->shape[0];
  int64_t *piv = pyrt_alloc((size_t)(n ? n : 1) * sizeof(int64_t));
  double *A = &a->data[0].f;
  lu_factor(A, n, piv);
  /* numpy's det is sign * exp(sum log|u_ii|) (umath_linalg's slogdet) */
  double sign = 1, logdet = 0;
  for (int64_t i = 0; i < n; ++i) {
    if (piv[i] != i) sign = -sign;
  }
  for (int64_t i = 0; i < n; ++i) {
    double d = A[i * n + i];
    if (d < 0) sign = -sign;
    logdet += log(fabs(d));
  }
  int singular = 0;
  for (int64_t i = 0; i < n; ++i) singular |= A[i * n + i] == 0;
  set_scalar_f(dst, singular ? 0.0 : sign * exp(logdet));
  free(piv);
}

static void linalg_inv(PV *dst, const PV *v) {
  NdArray *a = square_matrix(v);
  int64_t n = a->shape[0];
  NdArray *r = nd_new(NPD_FLOAT, 2, a->shape);
  for (int64_t i = 0; i < n; ++i) r->data[i * n + i].f = 1.0;
  lu_solve(&a->data[0].f, n, &r->data[0].f, n);
  set_nd(dst, r);
}

static void linalg_solve(PV *dst, const PV *av, const PV *bv) {
  NdArray *a = square_matrix(av);
  NdArray *b = as_array(bv, NULL);
  int64_t n = a->shape[0];
  if (b->ndim == 0 || b->ndim > 2) not_lowered("numpy.linalg.solve with this right-hand side");
  if (b->shape[0] != n) {
    pyrt_raise("ValueError",
               "solve: Input operand 1 has a mismatch in its core dimension 0, with gufunc signature (m,m),(m,n)->(m,n) "
               "(size %lld is different from %lld)",
               (long long)b->shape[0], (long long)n);
  }
  NdArray *r = nd_astype(b, NPD_FLOAT);
  lu_solve(&a->data[0].f, n, &r->data[0].f, b->ndim == 1 ? 1 : b->shape[1]);
  set_nd(dst, r);
}

static void linalg_norm(PV *dst, const PV *v) {
  NdArray *a = as_array(v, NULL);
  double s = 0;
  for (int64_t i = 0; i < a->size; ++i) {
    double x = cell_f(a->dtype, nd_cell(a, i));
    s += x * x;
  }
  set_scalar_f(dst, sqrt(s));
}

/* ---- sorting ---- */

static int cmp_cells(int dt, const NpCell *x, const NpCell *y) {
  if (dt == NPD_FLOAT) {
    double a = x->f, b = y->f;
    if (isnan(a)) return isnan(b) ? 0 : 1;   /* NaN sorts last, as numpy's */
    if (isnan(b)) return -1;
    return a < b ? -1 : a > b;
  }
  return x->i < y->i ? -1 : x->i > y->i;
}

/* A stable merge sort of the indices idx[0..n) by the values vals. */
static void merge_sort(int dt, const NpCell *vals, int64_t *idx, int64_t *tmp, int64_t n) {
  if (n < 2) return;
  int64_t h = n / 2;
  merge_sort(dt, vals, idx, tmp, h);
  merge_sort(dt, vals, idx + h, tmp, n - h);
  int64_t i = 0, j = h, k = 0;
  while (i < h && j < n) tmp[k++] = cmp_cells(dt, &vals[idx[j]], &vals[idx[i]]) < 0 ? idx[j++] : idx[i++];
  while (i < h) tmp[k++] = idx[i++];
  while (j < n) tmp[k++] = idx[j++];
  memcpy(idx, tmp, (size_t)n * sizeof(int64_t));
}

/* Sorts along an axis: the values (want_idx 0) or the indices that sort them. */
static NdArray *nd_sort(const NdArray *a, const PV *axis, int want_idx) {
  const NdArray *src = a;
  int ax;
  if (axis && axis->tag == PV_NONE) {
    src = nd_ravel(a);
    ax = 0;
  } else {
    if (a->ndim == 0) pyrt_raise("numpy.exceptions.AxisError", "axis -1 is out of bounds for array of dimension 0");
    ax = norm_axis(axis ? pyrt_index(axis) : -1, a->ndim);
  }
  NdArray *r = nd_new(want_idx ? NPD_INT : src->dtype, src->ndim, src->shape);
  int64_t len = src->shape[ax];
  int64_t outer = len ? src->size / len : 0;
  NpCell *vals = pyrt_alloc((size_t)(len ? len : 1) * sizeof(NpCell));
  int64_t *idx = pyrt_alloc((size_t)(len ? len : 1) * sizeof(int64_t)), *tmp = pyrt_alloc((size_t)(len ? len : 1) * sizeof(int64_t));
  for (int64_t o = 0; o < outer; ++o) {
    /* the start of line o: the index with ax = 0, other axes from o in C order */
    int64_t t = o, soff = 0, roff = 0;
    for (int k = src->ndim - 1; k >= 0; --k) {
      if (k == ax) continue;
      int64_t ix = t % src->shape[k];
      t /= src->shape[k];
      soff += ix * src->strides[k];
      roff += ix * r->strides[k];
    }
    for (int64_t i = 0; i < len; ++i) {
      vals[i] = src->data[soff + i * src->strides[ax]];
      idx[i] = i;
    }
    merge_sort(src->dtype, vals, idx, tmp, len);
    for (int64_t i = 0; i < len; ++i) {
      if (want_idx) r->data[roff + i * r->strides[ax]].i = idx[i];
      else r->data[roff + i * r->strides[ax]] = vals[idx[i]];
    }
  }
  free(vals);
  free(idx);
  free(tmp);
  return r;
}

/* ---- printing (numpy's arrayprint) ---- */

/* The digits of |x| (finite) as numpy's Dragon4 gives them in unique mode: the shortest that read back as x, cut at
 * `precision` digits after the point (positional) or after the first digit (scientific), correctly rounded there. */
static int float_digits(double x, int sci, int precision, char *d, int *decpt) {
  x = fabs(x);
  if (x == 0) {
    d[0] = '0';
    d[1] = 0;
    *decpt = 1;
    return 1;
  }
  int n = pyrt_shortest(x, d, decpt);
  int over = sci ? n - 1 > precision : n - *decpt > precision;
  if (!over) return n;
  char buf[400];
  if (sci) snprintf(buf, sizeof buf, "%.*e", precision, x);
  else snprintf(buf, sizeof buf, "%.*f", precision, x);
  /* digits and the point's place from buf */
  n = 0;
  int point = -1, e10 = 0, seen = 0;
  for (char *c = buf; *c; ++c) {
    if (*c == '.') point = n;
    else if (*c == 'e') {
      e10 = atoi(c + 1);
      break;
    } else if (*c >= '0' && *c <= '9') {
      if (!seen && *c == '0' && !sci) {
        if (point >= 0) --e10;   /* a leading zero after the point moves the point */
        continue;
      }
      seen = 1;
      d[n++] = *c;
    }
  }
  if (point < 0) point = n;
  if (!n) {
    d[0] = '0';
    d[1] = 0;
    *decpt = 1;
    return 1;
  }
  if (sci) *decpt = e10 + 1;
  else {
    /* buf is I.F with I possibly "0": the point's place counts the integer digits kept */
    const char *dot = strchr(buf, '.');
    int intdigits = dot ? (int)(dot - buf) : (int)strlen(buf);
    if (buf[0] == '0') intdigits = 0;
    *decpt = intdigits + (intdigits == 0 ? e10 : 0);
  }
  while (n > 1 && d[n - 1] == '0') --n;
  d[n] = 0;
  return n;
}

/* The positional text of x: the integer part (with the sign) and the fraction digits. */
static void positional_parts(double x, int precision, Sb *ip, Sb *fp) {
  char d[400];
  int decpt;
  int n = float_digits(x, 0, precision, d, &decpt);
  if (signbit(x)) sb_putc(ip, '-');
  if (decpt <= 0) {
    sb_putc(ip, '0');
    for (int i = 0; i < -decpt; ++i) sb_putc(fp, '0');
    sb_putn(fp, d, (size_t)n);
  } else if (decpt >= n) {
    sb_putn(ip, d, (size_t)n);
    for (int i = n; i < decpt; ++i) sb_putc(ip, '0');
  } else {
    sb_putn(ip, d, (size_t)decpt);
    sb_putn(fp, d + decpt, (size_t)(n - decpt));
  }
  if (n == 1 && d[0] == '0') {
    fp->n = 0;
    if (fp->p) fp->p[0] = 0;
  }
}

/* The scientific text of x: the mantissa's first digit (with the sign), its fraction digits, and the exponent. */
static void scientific_parts(double x, int precision, int min_digits, Sb *ip, Sb *fp, int *exp10) {
  char d[400];
  int decpt;
  int n = float_digits(x, 1, precision, d, &decpt);
  if (min_digits > n - 1 && x != 0) {
    char buf[400];
    snprintf(buf, sizeof buf, "%.*e", min_digits, fabs(x));
    n = 0;
    for (char *c = buf; *c && *c != 'e'; ++c) {
      if (*c >= '0' && *c <= '9') d[n++] = *c;
    }
    decpt = atoi(strchr(buf, 'e') + 1) + 1;
  }
  if (signbit(x)) sb_putc(ip, '-');
  sb_putc(ip, d[0]);
  sb_putn(fp, d + 1, (size_t)(n - 1));
  for (int i = n - 1; i < min_digits; ++i) sb_putc(fp, '0');
  *exp10 = x == 0 ? 0 : decpt - 1;
}

typedef struct Fmt {
  int dtype;
  int scalar0d;   /* a 0-d array: bool prints without its pad */
  /* floats */
  int exp_format, pad_left, pad_right, precision, min_digits, exp_size;
  /* ints */
  int width;
} Fmt;

static void fmt_fill(Fmt *f, const NdArray *data, const char *keep) {
  f->exp_format = 0;
  f->pad_left = f->pad_right = 0;
  f->precision = 8;
  f->min_digits = 0;
  f->exp_size = -1;
  f->width = 0;
  if (f->dtype == NPD_INT) {
    int64_t mx = 0, mn = 0;
    int have = 0;
    for (int64_t i = 0; i < data->size; ++i) {
      if (keep && !keep[i]) continue;
      int64_t x = nd_cell(data, i)->i;
      if (!have || x > mx) mx = x;
      if (!have || x < mn) mn = x;
      have = 1;
    }
    char b1[32], b2[32];
    int l1 = snprintf(b1, sizeof b1, "%lld", (long long)mx), l2 = snprintf(b2, sizeof b2, "%lld", (long long)mn);
    f->width = have ? (l1 > l2 ? l1 : l2) : 0;
    return;
  }
  if (f->dtype != NPD_FLOAT) return;
  double mx = 0, mn = 0;
  int have = 0, nfinite = 0, nonfinite = 0, neginf = 0;
  for (int64_t i = 0; i < data->size; ++i) {
    if (keep && !keep[i]) continue;
    double x = nd_cell(data, i)->f;
    if (!isfinite(x)) {
      ++nonfinite;
      if (isinf(x) && x < 0) neginf = 1;
      continue;
    }
    ++nfinite;
    double ax = fabs(x);
    if (ax == 0) continue;
    if (!have || ax > mx) mx = ax;
    if (!have || ax < mn) mn = ax;
    have = 1;
  }
  if (have && (mx >= 1.e8 || mn < 0.0001 || mx / mn > 1000.)) f->exp_format = 1;
  if (nfinite == 0) {
    f->pad_left = f->pad_right = 0;
  } else if (f->exp_format) {
    int prec = 0, expmax = 0, padl = 0;
    for (int64_t i = 0; i < data->size; ++i) {
      if (keep && !keep[i]) continue;
      double x = nd_cell(data, i)->f;
      if (!isfinite(x)) continue;
      Sb ip = {0}, fp = {0};
      int e;
      scientific_parts(x, 8, 0, &ip, &fp, &e);
      if ((int)fp.n > prec) prec = (int)fp.n;
      char eb[16];
      int el = snprintf(eb, sizeof eb, "%02d", e < 0 ? -e : e);
      if (el > expmax) expmax = el;
      if ((int)ip.n > padl) padl = (int)ip.n;
      free(ip.p);
      free(fp.p);
    }
    f->exp_size = expmax;
    f->precision = prec;
    f->min_digits = prec;
    f->pad_left = padl;
    f->pad_right = f->exp_size + 2 + f->precision;
  } else {
    int padl = 0, padr = 0;
    for (int64_t i = 0; i < data->size; ++i) {
      if (keep && !keep[i]) continue;
      double x = nd_cell(data, i)->f;
      if (!isfinite(x)) continue;
      Sb ip = {0}, fp = {0};
      positional_parts(x, 8, &ip, &fp);
      if ((int)ip.n > padl) padl = (int)ip.n;
      if ((int)fp.n > padr) padr = (int)fp.n;
      free(ip.p);
      free(fp.p);
    }
    f->pad_left = padl;
    f->pad_right = padr;
  }
  if (nonfinite) {
    int offset = f->pad_right + 1;
    int need = 3 - offset, need2 = 3 + neginf - offset;
    if (need > f->pad_left) f->pad_left = need;
    if (need2 > f->pad_left) f->pad_left = need2;
  }
}

static void fmt_elem(Sb *b, const Fmt *f, const NpCell *c) {
  if (f->dtype == NPD_BOOL) {
    sb_puts(b, c->i ? (f->scalar0d ? "True" : " True") : "False");
    return;
  }
  if (f->dtype == NPD_INT) {
    sb_printf(b, "%*lld", f->width, (long long)c->i);
    return;
  }
  double x = c->f;
  if (!isfinite(x)) {
    const char *t = isnan(x) ? "nan" : x < 0 ? "-inf" : "inf";
    int pad = f->pad_left + f->pad_right + 1 - (int)strlen(t);
    for (int i = 0; i < pad; ++i) sb_putc(b, ' ');
    sb_puts(b, t);
    return;
  }
  Sb ip = {0}, fp = {0};
  if (f->exp_format) {
    int e;
    scientific_parts(x, f->precision, f->min_digits, &ip, &fp, &e);
    for (int i = (int)ip.n; i < f->pad_left; ++i) sb_putc(b, ' ');
    sb_putn(b, ip.p, ip.n);
    sb_putc(b, '.');
    if (fp.n) sb_putn(b, fp.p, fp.n);
    sb_printf(b, "e%c%0*d", e < 0 ? '-' : '+', f->exp_size, e < 0 ? -e : e);
  } else {
    positional_parts(x, f->precision, &ip, &fp);
    for (int i = (int)ip.n; i < f->pad_left; ++i) sb_putc(b, ' ');
    sb_putn(b, ip.p, ip.n);
    sb_putc(b, '.');
    if (fp.n) sb_putn(b, fp.p, fp.n);
    for (int i = (int)fp.n; i < f->pad_right; ++i) sb_putc(b, ' ');
  }
  free(ip.p);
  free(fp.p);
}

typedef struct Printer {
  const NdArray *a;
  Fmt f;
  const char *sep;
  int summary;
  int64_t idx[NP_MAXDIM];
} Printer;

static void extend_line(Sb *s, Sb *line, const char *word, int line_width, const char *next_prefix) {
  int needs_wrap = (int)line->n + (int)strlen(word) > line_width;
  if ((int)line->n <= (int)strlen(next_prefix)) needs_wrap = 0;
  if (needs_wrap) {
    size_t n = line->n;
    while (n > 0 && line->p[n - 1] == ' ') --n;
    sb_putn(s, line->p, n);
    sb_putc(s, '\n');
    line->n = 0;
    sb_puts(line, next_prefix);
  }
  sb_puts(line, word);
}

static char *recurse(Printer *pr, int axis, const char *hanging, int width) {
  const NdArray *a = pr->a;
  int left = a->ndim - axis;
  Sb s = {0};
  if (left == 0) {
    int64_t off = 0;
    for (int k = 0; k < a->ndim; ++k) off += pr->idx[k] * a->strides[k];
    fmt_elem(&s, &pr->f, a->data + off);
    if (!s.p) sb_puts(&s, "");
    return s.p;
  }
  size_t hl = strlen(hanging);
  char *next_hanging = pyrt_alloc(hl + 2);
  memcpy(next_hanging, hanging, hl);
  next_hanging[hl] = ' ';
  int next_width = width - 1;
  int64_t len = a->shape[axis];
  int show = pr->summary && 6 < len;
  int64_t leading = show ? 3 : 0, trailing = show ? 3 : len;
  size_t seplen = strlen(pr->sep);
  size_t sepr = seplen;
  while (sepr > 0 && pr->sep[sepr - 1] == ' ') --sepr;
  if (left == 1) {
    int elem_width = width - (sepr > 1 ? (int)sepr : 1);
    Sb line = {0};
    sb_puts(&line, hanging);
    for (int64_t i = 0; i < leading; ++i) {
      pr->idx[axis] = i;
      char *w = recurse(pr, axis + 1, next_hanging, next_width);
      extend_line(&s, &line, w, elem_width, hanging);
      free(w);
      sb_puts(&line, pr->sep);
    }
    if (show) {
      extend_line(&s, &line, "...", elem_width, hanging);
      sb_puts(&line, pr->sep);
    }
    for (int64_t i = trailing; i > 1; --i) {
      pr->idx[axis] = len - i;
      char *w = recurse(pr, axis + 1, next_hanging, next_width);
      extend_line(&s, &line, w, elem_width, hanging);
      free(w);
      sb_puts(&line, pr->sep);
    }
    pr->idx[axis] = len - 1;
    char *w = recurse(pr, axis + 1, next_hanging, next_width);
    extend_line(&s, &line, w, elem_width, hanging);
    free(w);
    sb_putn(&s, line.p, line.n);
    free(line.p);
  } else {
    Sb line_sep = {0};
    sb_putn(&line_sep, pr->sep, sepr);
    for (int i = 0; i < left - 1; ++i) sb_putc(&line_sep, '\n');
    for (int64_t i = 0; i < leading; ++i) {
      pr->idx[axis] = i;
      char *w = recurse(pr, axis + 1, next_hanging, next_width);
      sb_puts(&s, hanging);
      sb_puts(&s, w);
      sb_puts(&s, line_sep.p);
      free(w);
    }
    if (show) {
      sb_puts(&s, hanging);
      sb_puts(&s, "...");
      sb_puts(&s, line_sep.p);
    }
    for (int64_t i = trailing; i > 1; --i) {
      pr->idx[axis] = len - i;
      char *w = recurse(pr, axis + 1, next_hanging, next_width);
      sb_puts(&s, hanging);
      sb_puts(&s, w);
      sb_puts(&s, line_sep.p);
      free(w);
    }
    pr->idx[axis] = len - 1;
    char *w = recurse(pr, axis + 1, next_hanging, next_width);
    sb_puts(&s, hanging);
    sb_puts(&s, w);
    free(w);
    free(line_sep.p);
  }
  free(next_hanging);
  Sb out = {0};
  sb_putc(&out, '[');
  if (s.n > hl) sb_putn(&out, s.p + hl, s.n - hl);
  sb_putc(&out, ']');
  free(s.p);
  return out.p;
}

/* array2string: the elements kept by summarization (more than 1000 elements: 3 at each end of each axis) decide the
 * format. */
static void array2string(Sb *b, const NdArray *a, const char *sep, const char *prefix, int line_width) {
  if (a->size == 0) {
    sb_puts(b, "[]");
    return;
  }
  Printer pr;
  pr.a = a;
  pr.sep = sep;
  pr.summary = a->size > 1000;
  pr.f.dtype = a->dtype;
  pr.f.scalar0d = a->ndim == 0;
  char *keep = NULL;
  if (pr.summary) {
    keep = pyrt_alloc((size_t)a->size);
    for (int64_t i = 0; i < a->size; ++i) {
      int64_t t = i;
      int in = 1;
      for (int k = a->ndim - 1; k >= 0; --k) {
        int64_t ix = t % a->shape[k];
        t /= a->shape[k];
        if (a->shape[k] > 6 && ix >= 3 && ix < a->shape[k] - 3) in = 0;
      }
      keep[i] = (char)in;
    }
  }
  fmt_fill(&pr.f, a, keep);
  free(keep);
  size_t pl = strlen(prefix);
  char *next_prefix = pyrt_alloc(pl + 2);
  next_prefix[0] = ' ';
  for (size_t i = 0; i < pl; ++i) next_prefix[i + 1] = ' ';
  char *s = recurse(&pr, 0, next_prefix, line_width);
  sb_puts(b, s);
  free(s);
  free(next_prefix);
}

static void scalar_str(Sb *b, int dt, NpCell c) {
  if (dt == NPD_FLOAT) pyrt_float_repr(b, c.f);
  else if (dt == NPD_INT) sb_printf(b, "%lld", (long long)c.i);
  else sb_puts(b, c.i ? "True" : "False");
}

static const char *func_name(int64_t id);
static int func_is_ufunc(int64_t id);

void np_str(Sb *b, const PV *v) {
  switch (v->tag) {
    case PV_NPSCALAR: scalar_str(b, (int)v->b, scalar_cell(v)); return;
    case PV_DTYPE:
      if (v->b) sb_puts(b, v->a < NPD_NTYPES ? dtype_names[v->a] : unsupported_dtypes[v->a - NPD_NTYPES]);
      else np_repr(b, v);
      return;
    case PV_NPFUNC: np_repr(b, v); return;
    default: {
      const NdArray *a = ptr_of(v);
      if (a->ndim == 0) {
        scalar_str(b, a->dtype, a->data[0]);
        return;
      }
      array2string(b, a, " ", "", 75);
      return;
    }
  }
}

void np_repr(Sb *b, const PV *v) {
  switch (v->tag) {
    case PV_NPSCALAR: {
      int dt = (int)v->b;
      if (dt == NPD_BOOL) {
        sb_puts(b, v->a ? "np.True_" : "np.False_");
        return;
      }
      sb_printf(b, "np.%s(", dtype_names[dt]);
      scalar_str(b, dt, scalar_cell(v));
      sb_putc(b, ')');
      return;
    }
    case PV_DTYPE: {
      const char *n = v->a < NPD_NTYPES ? dtype_names[v->a] : unsupported_dtypes[v->a - NPD_NTYPES];
      if (v->b) sb_printf(b, "dtype('%s')", n);
      else sb_printf(b, "<class 'numpy.%s'>", n);
      return;
    }
    case PV_NPFUNC:
      if (func_is_ufunc(v->a)) sb_printf(b, "<ufunc '%s'>", func_name(v->a));
      else sb_printf(b, "<function %s>", func_name(v->a));
      return;
    default: {
      const NdArray *a = ptr_of(v);
      Sb body = {0};
      if (a->size == 0) sb_puts(&body, "[]");
      else array2string(&body, a, ", ", "array(", 74);
      size_t start = b->n;   /* this repr's own text starts here (b may hold an enclosing list's) */
      sb_puts(b, "array(");
      sb_putn(b, body.p, body.n);
      free(body.p);
      Sb extras = {0};
      if ((a->size == 0 && !(a->ndim == 1 && a->shape[0] == 0)) || a->size > 1000) {
        sb_puts(&extras, "shape=");
        shape_text(&extras, a->ndim, a->shape, 1);
      }
      if (a->size == 0) {
        if (extras.n) sb_puts(&extras, ", ");
        sb_printf(&extras, "dtype=%s", dtype_names[a->dtype]);
      }
      if (!extras.n) {
        sb_putc(b, ')');
        return;
      }
      sb_putc(b, ',');
      sb_putc(&extras, ')');
      /* the extras go on a new line when they would pass the line width */
      size_t last = b->n;
      while (last > start && b->p[last - 1] != '\n') --last;
      int last_len = (int)(b->n - last);
      if (last_len + (int)extras.n + 1 > 75) sb_puts(b, "\n      ");
      else sb_putc(b, ' ');
      sb_putn(b, extras.p, extras.n);
      free(extras.p);
      return;
    }
  }
}

/* ---- conversions to Python values ---- */

static void cell_to_py(PV *dst, int dt, const NpCell *c) {
  if (dt == NPD_FLOAT) set_float(dst, c->f);
  else if (dt == NPD_INT) set_int(dst, c->i);
  else set_bool(dst, (int)c->i);
}

static void tolist(PV *dst, const NdArray *a, int axis, int64_t off) {
  if (axis == a->ndim) {
    cell_to_py(dst, a->dtype, a->data + off);
    return;
  }
  PyList *l = new_list(a->shape[axis]);
  for (int64_t i = 0; i < a->shape[axis]; ++i) tolist(&l->items[i], a, axis + 1, off + i * a->strides[axis]);
  set_list(dst, l);
}

double np_to_double(const PV *v, const char *what) {
  if (v->tag == PV_NPSCALAR) return v->b == NPD_FLOAT ? pv_float(v) : (double)v->a;
  const NdArray *a = ptr_of(v);
  if (a->size != 1) pyrt_raise("TypeError", "only length-1 arrays can be converted to Python scalars");
  (void)what;
  return cell_f(a->dtype, nd_cell(a, 0));
}

int64_t np_to_int(const PV *v, const char *what) {
  if (v->tag == PV_NPSCALAR) return v->b == NPD_FLOAT ? f2i(pv_float(v)) : v->a;
  const NdArray *a = ptr_of(v);
  if (a->size != 1) pyrt_raise("TypeError", "only length-1 arrays can be converted to Python scalars");
  (void)what;
  const NpCell *c = nd_cell(a, 0);
  if (a->dtype == NPD_FLOAT) {
    if (isnan(c->f)) pyrt_raise("ValueError", "cannot convert float NaN to integer");
    if (isinf(c->f)) pyrt_raise("OverflowError", "cannot convert float infinity to integer");
    return f2i(c->f);
  }
  return c->i;
}

int np_abs(PV *dst, const PV *v) {
  if (!np_is_np(v)) return 0;
  set_result(dst, nd_unop(U_ABS, as_array(v, NULL)));
  return 1;
}

static NdArray *nd_round(const NdArray *a, int64_t decimals) {
  if (a->dtype != NPD_FLOAT) {
    if (decimals < 0) not_lowered("np.round of an integer array to negative decimals");
    if (a->dtype == NPD_BOOL) not_lowered("a float16 result (np.round of a bool array)");
    return nd_copy(a);
  }
  NdArray *r = nd_new(NPD_FLOAT, a->ndim, a->shape);
  double f = pow(10.0, (double)(decimals < 0 ? -decimals : decimals));
  for (int64_t i = 0; i < a->size; ++i) {
    double x = nd_cell(a, i)->f, y;
    if (decimals == 0) y = nearbyint(x);
    else if (decimals > 0) y = nearbyint(x * f) / f;
    else y = nearbyint(x / f) * f;
    r->data[i].f = y;
  }
  return r;
}

int np_round(PV *dst, const PV *v, const PV *ndigits) {
  if (!np_is_np(v)) return 0;
  if (v->tag == PV_NPSCALAR && !ndigits) {
    /* round(np.float64) is a Python int, as float's */
    if (v->b == NPD_FLOAT) {
      double x = pv_float(v);
      if (isnan(x)) pyrt_raise("ValueError", "cannot convert float NaN to integer");
      if (isinf(x)) pyrt_raise("OverflowError", "cannot convert float infinity to integer");
      set_int(dst, f2i(nearbyint(x)));
    } else {
      set_int(dst, v->a);
    }
    return 1;
  }
  set_result(dst, nd_round(as_array(v, NULL), ndigits ? pyrt_index(ndigits) : 0));
  return 1;
}

/* ---- the functions of numpy and numpy.linalg ---- */

enum { K_UNARY, K_BINARY, K_OTHER };

enum {
  F_ARRAY, F_ASARRAY, F_ZEROS, F_ONES, F_EMPTY, F_FULL, F_ZEROS_LIKE, F_ONES_LIKE, F_EMPTY_LIKE, F_FULL_LIKE, F_ARANGE,
  F_LINSPACE, F_EYE, F_IDENTITY, F_DIAG, F_SUM, F_PROD, F_MEAN, F_STD, F_VAR, F_MIN, F_MAX, F_ARGMIN, F_ARGMAX, F_ALL,
  F_ANY, F_CUMSUM, F_CUMPROD, F_COUNT_NONZERO, F_MEDIAN, F_WHERE, F_CLIP, F_DOT, F_MATMUL, F_OUTER, F_TRACE,
  F_TRANSPOSE, F_RESHAPE, F_RAVEL, F_CONCATENATE, F_STACK, F_VSTACK, F_HSTACK, F_EXPAND_DIMS, F_SQUEEZE, F_SWAPAXES,
  F_FLIP, F_COPY, F_SORT, F_ARGSORT, F_UNIQUE, F_NONZERO, F_ALLCLOSE, F_ISCLOSE, F_ARRAY_EQUAL, F_ROUND, F_SHAPE,
  F_NDIM, F_SIZE, F_ATLEAST_1D, F_ATLEAST_2D, F_NORM, F_DET, F_INV, F_SOLVE
};

typedef struct NpFunc {
  const char *name;
  int module;
  int kind;
  int code;
} NpFunc;

static const NpFunc funcs[] = {
  {"array", PYMOD_NUMPY, K_OTHER, F_ARRAY}, {"asarray", PYMOD_NUMPY, K_OTHER, F_ASARRAY},
  {"zeros", PYMOD_NUMPY, K_OTHER, F_ZEROS}, {"ones", PYMOD_NUMPY, K_OTHER, F_ONES},
  {"empty", PYMOD_NUMPY, K_OTHER, F_EMPTY}, {"full", PYMOD_NUMPY, K_OTHER, F_FULL},
  {"zeros_like", PYMOD_NUMPY, K_OTHER, F_ZEROS_LIKE}, {"ones_like", PYMOD_NUMPY, K_OTHER, F_ONES_LIKE},
  {"empty_like", PYMOD_NUMPY, K_OTHER, F_EMPTY_LIKE}, {"full_like", PYMOD_NUMPY, K_OTHER, F_FULL_LIKE},
  {"arange", PYMOD_NUMPY, K_OTHER, F_ARANGE}, {"linspace", PYMOD_NUMPY, K_OTHER, F_LINSPACE},
  {"eye", PYMOD_NUMPY, K_OTHER, F_EYE}, {"identity", PYMOD_NUMPY, K_OTHER, F_IDENTITY},
  {"diag", PYMOD_NUMPY, K_OTHER, F_DIAG}, {"sum", PYMOD_NUMPY, K_OTHER, F_SUM},
  {"prod", PYMOD_NUMPY, K_OTHER, F_PROD}, {"mean", PYMOD_NUMPY, K_OTHER, F_MEAN},
  {"std", PYMOD_NUMPY, K_OTHER, F_STD}, {"var", PYMOD_NUMPY, K_OTHER, F_VAR},
  {"min", PYMOD_NUMPY, K_OTHER, F_MIN}, {"max", PYMOD_NUMPY, K_OTHER, F_MAX},
  {"amin", PYMOD_NUMPY, K_OTHER, F_MIN}, {"amax", PYMOD_NUMPY, K_OTHER, F_MAX},
  {"argmin", PYMOD_NUMPY, K_OTHER, F_ARGMIN}, {"argmax", PYMOD_NUMPY, K_OTHER, F_ARGMAX},
  {"all", PYMOD_NUMPY, K_OTHER, F_ALL}, {"any", PYMOD_NUMPY, K_OTHER, F_ANY},
  {"cumsum", PYMOD_NUMPY, K_OTHER, F_CUMSUM}, {"cumprod", PYMOD_NUMPY, K_OTHER, F_CUMPROD},
  {"count_nonzero", PYMOD_NUMPY, K_OTHER, F_COUNT_NONZERO}, {"median", PYMOD_NUMPY, K_OTHER, F_MEDIAN},
  {"where", PYMOD_NUMPY, K_OTHER, F_WHERE}, {"clip", PYMOD_NUMPY, K_OTHER, F_CLIP},
  {"dot", PYMOD_NUMPY, K_OTHER, F_DOT}, {"matmul", PYMOD_NUMPY, K_OTHER, F_MATMUL},
  {"outer", PYMOD_NUMPY, K_OTHER, F_OUTER}, {"trace", PYMOD_NUMPY, K_OTHER, F_TRACE},
  {"transpose", PYMOD_NUMPY, K_OTHER, F_TRANSPOSE}, {"reshape", PYMOD_NUMPY, K_OTHER, F_RESHAPE},
  {"ravel", PYMOD_NUMPY, K_OTHER, F_RAVEL}, {"concatenate", PYMOD_NUMPY, K_OTHER, F_CONCATENATE},
  {"stack", PYMOD_NUMPY, K_OTHER, F_STACK}, {"vstack", PYMOD_NUMPY, K_OTHER, F_VSTACK},
  {"hstack", PYMOD_NUMPY, K_OTHER, F_HSTACK}, {"expand_dims", PYMOD_NUMPY, K_OTHER, F_EXPAND_DIMS},
  {"squeeze", PYMOD_NUMPY, K_OTHER, F_SQUEEZE}, {"swapaxes", PYMOD_NUMPY, K_OTHER, F_SWAPAXES},
  {"flip", PYMOD_NUMPY, K_OTHER, F_FLIP}, {"copy", PYMOD_NUMPY, K_OTHER, F_COPY},
  {"sort", PYMOD_NUMPY, K_OTHER, F_SORT}, {"argsort", PYMOD_NUMPY, K_OTHER, F_ARGSORT},
  {"unique", PYMOD_NUMPY, K_OTHER, F_UNIQUE}, {"nonzero", PYMOD_NUMPY, K_OTHER, F_NONZERO},
  {"allclose", PYMOD_NUMPY, K_OTHER, F_ALLCLOSE}, {"isclose", PYMOD_NUMPY, K_OTHER, F_ISCLOSE},
  {"array_equal", PYMOD_NUMPY, K_OTHER, F_ARRAY_EQUAL}, {"round", PYMOD_NUMPY, K_OTHER, F_ROUND},
  {"around", PYMOD_NUMPY, K_OTHER, F_ROUND}, {"shape", PYMOD_NUMPY, K_OTHER, F_SHAPE},
  {"ndim", PYMOD_NUMPY, K_OTHER, F_NDIM}, {"size", PYMOD_NUMPY, K_OTHER, F_SIZE},
  {"atleast_1d", PYMOD_NUMPY, K_OTHER, F_ATLEAST_1D}, {"atleast_2d", PYMOD_NUMPY, K_OTHER, F_ATLEAST_2D},
  {"abs", PYMOD_NUMPY, K_UNARY, U_ABS}, {"absolute", PYMOD_NUMPY, K_UNARY, U_ABS},
  {"negative", PYMOD_NUMPY, K_UNARY, U_NEG}, {"positive", PYMOD_NUMPY, K_UNARY, U_POS},
  {"invert", PYMOD_NUMPY, K_UNARY, U_INVERT}, {"bitwise_not", PYMOD_NUMPY, K_UNARY, U_INVERT},
  {"sqrt", PYMOD_NUMPY, K_UNARY, U_SQRT}, {"exp", PYMOD_NUMPY, K_UNARY, U_EXP}, {"log", PYMOD_NUMPY, K_UNARY, U_LOG},
  {"log2", PYMOD_NUMPY, K_UNARY, U_LOG2}, {"log10", PYMOD_NUMPY, K_UNARY, U_LOG10},
  {"sin", PYMOD_NUMPY, K_UNARY, U_SIN}, {"cos", PYMOD_NUMPY, K_UNARY, U_COS}, {"tan", PYMOD_NUMPY, K_UNARY, U_TAN},
  {"arcsin", PYMOD_NUMPY, K_UNARY, U_ARCSIN}, {"arccos", PYMOD_NUMPY, K_UNARY, U_ARCCOS},
  {"arctan", PYMOD_NUMPY, K_UNARY, U_ARCTAN}, {"sinh", PYMOD_NUMPY, K_UNARY, U_SINH},
  {"cosh", PYMOD_NUMPY, K_UNARY, U_COSH}, {"tanh", PYMOD_NUMPY, K_UNARY, U_TANH},
  {"floor", PYMOD_NUMPY, K_UNARY, U_FLOOR}, {"ceil", PYMOD_NUMPY, K_UNARY, U_CEIL},
  {"trunc", PYMOD_NUMPY, K_UNARY, U_TRUNC}, {"rint", PYMOD_NUMPY, K_UNARY, U_RINT},
  {"sign", PYMOD_NUMPY, K_UNARY, U_SIGN}, {"square", PYMOD_NUMPY, K_UNARY, U_SQUARE},
  {"isnan", PYMOD_NUMPY, K_UNARY, U_ISNAN}, {"isinf", PYMOD_NUMPY, K_UNARY, U_ISINF},
  {"isfinite", PYMOD_NUMPY, K_UNARY, U_ISFINITE}, {"logical_not", PYMOD_NUMPY, K_UNARY, U_LNOT},
  {"expm1", PYMOD_NUMPY, K_UNARY, U_EXPM1}, {"log1p", PYMOD_NUMPY, K_UNARY, U_LOG1P},
  {"cbrt", PYMOD_NUMPY, K_UNARY, U_CBRT}, {"exp2", PYMOD_NUMPY, K_UNARY, U_EXP2},
  {"reciprocal", PYMOD_NUMPY, K_UNARY, U_RECIPROCAL}, {"deg2rad", PYMOD_NUMPY, K_UNARY, U_DEG2RAD},
  {"rad2deg", PYMOD_NUMPY, K_UNARY, U_RAD2DEG}, {"signbit", PYMOD_NUMPY, K_UNARY, U_SIGNBIT},
  {"add", PYMOD_NUMPY, K_BINARY, OP_ADD}, {"subtract", PYMOD_NUMPY, K_BINARY, OP_SUB},
  {"multiply", PYMOD_NUMPY, K_BINARY, OP_MUL}, {"divide", PYMOD_NUMPY, K_BINARY, OP_DIV},
  {"true_divide", PYMOD_NUMPY, K_BINARY, OP_DIV}, {"floor_divide", PYMOD_NUMPY, K_BINARY, OP_FLOORDIV},
  {"mod", PYMOD_NUMPY, K_BINARY, OP_MOD}, {"remainder", PYMOD_NUMPY, K_BINARY, OP_MOD},
  {"fmod", PYMOD_NUMPY, K_BINARY, OP_FMOD}, {"power", PYMOD_NUMPY, K_BINARY, OP_POW},
  {"maximum", PYMOD_NUMPY, K_BINARY, OP_MAXIMUM}, {"minimum", PYMOD_NUMPY, K_BINARY, OP_MINIMUM},
  {"arctan2", PYMOD_NUMPY, K_BINARY, OP_ARCTAN2}, {"hypot", PYMOD_NUMPY, K_BINARY, OP_HYPOT},
  {"logical_and", PYMOD_NUMPY, K_BINARY, OP_LAND}, {"logical_or", PYMOD_NUMPY, K_BINARY, OP_LOR},
  {"logical_xor", PYMOD_NUMPY, K_BINARY, OP_LXOR}, {"bitwise_and", PYMOD_NUMPY, K_BINARY, OP_AND},
  {"bitwise_or", PYMOD_NUMPY, K_BINARY, OP_OR}, {"bitwise_xor", PYMOD_NUMPY, K_BINARY, OP_XOR},
  {"left_shift", PYMOD_NUMPY, K_BINARY, OP_LSHIFT}, {"right_shift", PYMOD_NUMPY, K_BINARY, OP_RSHIFT},
  {"equal", PYMOD_NUMPY, K_BINARY, OP_EQ}, {"not_equal", PYMOD_NUMPY, K_BINARY, OP_NE},
  {"less", PYMOD_NUMPY, K_BINARY, OP_LT}, {"less_equal", PYMOD_NUMPY, K_BINARY, OP_LE},
  {"greater", PYMOD_NUMPY, K_BINARY, OP_GT}, {"greater_equal", PYMOD_NUMPY, K_BINARY, OP_GE},
  {"norm", PYMOD_LINALG, K_OTHER, F_NORM}, {"det", PYMOD_LINALG, K_OTHER, F_DET},
  {"inv", PYMOD_LINALG, K_OTHER, F_INV}, {"solve", PYMOD_LINALG, K_OTHER, F_SOLVE},
};
enum { NFUNCS = sizeof funcs / sizeof funcs[0] };

static const char *random_func_name(int64_t k);
static const char *func_name(int64_t id) { return id >= NFUNCS ? random_func_name(id - NFUNCS) : funcs[id].name; }
static int func_is_ufunc(int64_t id) { return id < NFUNCS && funcs[id].kind != K_OTHER; }

static int opt_bool(const PV *v) { return v && v->tag != PV_NONE ? pyrt_truth((PV *)v) : 0; }

/* The result of a reduction over `axis`: a scalar when no axis is left (and keepdims is off), as numpy's. */
static void reduction(PV *dst, int op, const PV *x, const PV *axis, const PV *keepdims, const PV *dtype) {
  NdArray *a = as_array(x, NULL);
  int red[NP_MAXDIM];
  parse_axes(axis, a->ndim, red);
  int keep = opt_bool(keepdims);
  int outdt;
  switch (op) {
    case R_SUM:
    case R_PROD: outdt = sum_dtype(a->dtype); break;
    case R_ALL:
    case R_ANY: outdt = NPD_BOOL; break;
    case R_COUNT: outdt = NPD_INT; break;
    default: outdt = a->dtype; break;
  }
  if (dtype && dtype->tag != PV_NONE) {
    outdt = parse_dtype(dtype);
    a = nd_astype(a, outdt);
  }
  set_result(dst, nd_reduce(op, a, red, keep, outdt));
}

static void argreduce(PV *dst, int op, const PV *x, const PV *axis, const PV *keepdims) {
  NdArray *a = as_array(x, NULL);
  int red[NP_MAXDIM];
  if (!axis || axis->tag == PV_NONE) {
    if (opt_bool(keepdims)) not_lowered("argmin/argmax with keepdims and no axis");
    a = nd_ravel(a);
    red[0] = 1;
  } else {
    if (axis->tag == PV_TUPLE || axis->tag == PV_LIST) pyrt_raise("TypeError", "'tuple' object cannot be interpreted as an integer");
    for (int k = 0; k < a->ndim; ++k) red[k] = 0;
    red[norm_axis(pyrt_index(axis), a->ndim)] = 1;
  }
  set_result(dst, nd_reduce(op, a, red, opt_bool(keepdims), NPD_INT));
}

static int dtype_of_fill(const PV *v) {
  if (v->tag == PV_NPSCALAR) return (int)v->b;
  if (v->tag == PV_NDARRAY) return ((const NdArray *)ptr_of(v))->dtype;
  int dt = py_scalar_dtype(v);
  if (dt < 0) not_lowered("np.full with a value that is not a number");
  return dt;
}

static NdArray *filled(int dt, int nd, const int64_t *shape, const PV *value) {
  NdArray *r = nd_new(dt, nd, shape);
  nd_assign(r, as_array(value, NULL));
  return r;
}

static void make_tuple_of(PV *dst, int n, NdArray **arrs) {
  PyTuple *t = new_tuple(n);
  for (int k = 0; k < n; ++k) set_nd(&t->items[k], arrs[k]);
  set_tuple(dst, t);
}

static NdArray *nd_nonzero_axis(const NdArray *a, int axis, int64_t count) {
  NdArray *r = nd_new(NPD_INT, 1, &count);
  int64_t at = 0;
  for (int64_t i = 0; i < a->size; ++i) {
    const NpCell *c = nd_cell(a, i);
    if (a->dtype == NPD_FLOAT ? c->f == 0 : c->i == 0) continue;
    int64_t t = i, ix = 0;
    for (int k = a->ndim - 1; k >= 0; --k) {
      int64_t v = t % a->shape[k];
      t /= a->shape[k];
      if (k == axis) ix = v;
    }
    r->data[at++].i = ix;
  }
  return r;
}

static void nonzero(PV *dst, const NdArray *a) {
  if (a->ndim == 0) not_lowered("np.nonzero of a 0-d array");
  int64_t count = 0;
  for (int64_t i = 0; i < a->size; ++i) {
    const NpCell *c = nd_cell(a, i);
    count += a->dtype == NPD_FLOAT ? c->f != 0 : c->i != 0;
  }
  NdArray *arrs[NP_MAXDIM];
  for (int k = 0; k < a->ndim; ++k) arrs[k] = nd_nonzero_axis(a, k, count);
  make_tuple_of(dst, a->ndim, arrs);
}

static double np_to_double_any(const PV *v) {
  if (v->tag == PV_FLOAT) return pv_float(v);
  if (v->tag == PV_INT || v->tag == PV_BOOL) return (double)v->a;
  if (np_is_np(v)) return np_to_double(v, "float");
  pyrt_raise("TypeError", "must be real number, not %s", pyrt_type_name(v));
}

static NdArray *nd_isclose(const PV *x, const PV *y, const PV *rtolv, const PV *atolv, const PV *equal_nan) {
  NdArray *a = as_array(x, NULL), *b = as_array(y, NULL);
  double rtol = rtolv ? np_to_double_any(rtolv) : 1e-05, atol = atolv ? np_to_double_any(atolv) : 1e-08;
  NdArray *ops[3] = {NULL, a, b};
  int64_t shape[NP_MAXDIM];
  int nd = broadcast_shape(2, ops + 1, shape);
  NdArray *r = nd_new(NPD_BOOL, nd, shape);
  ops[0] = r;
  NpIter it;
  iter_init(&it, nd, shape, 3, ops);
  int en = opt_bool(equal_nan);
  for (int64_t i = 0; i < r->size; ++i, iter_next(&it)) {
    double p = cell_f(a->dtype, it.p[1]), q = cell_f(b->dtype, it.p[2]);
    int v = (fabs(p - q) <= atol + rtol * fabs(q) && isfinite(q)) || p == q;
    if (en && isnan(p) && isnan(q)) v = 1;
    it.p[0]->i = v;
  }
  return r;
}

static int nd_all(const NdArray *a) {
  for (int64_t i = 0; i < a->size; ++i) {
    if (!nd_cell(a, i)->i) return 0;
  }
  return 1;
}

static NdArray *nd_arange(const Args *args) {
  static const char *const names[] = {"start", "stop", "step", "dtype"};
  PV *p[4];
  bind_args("arange", args, names, 4, 1, p);
  const PV *start = p[0], *stop = p[1], *step = p[2];
  PV zero;
  set_int(&zero, 0);
  if (!stop || stop->tag == PV_NONE) {
    stop = start;
    start = &zero;
  }
  PV one;
  set_int(&one, 1);
  if (!step || step->tag == PV_NONE) step = &one;
  int dt = NPD_INT;
  const PV *vals[3] = {start, stop, step};
  for (int k = 0; k < 3; ++k) {
    int sd = vals[k]->tag == PV_NPSCALAR ? (int)vals[k]->b : py_scalar_dtype(vals[k]);
    if (sd < 0) pyrt_raise("TypeError", "unsupported operand type for arange: '%s'", pyrt_type_name(vals[k]));
    if (sd == NPD_FLOAT) dt = NPD_FLOAT;
  }
  int outdt = (p[3] && p[3]->tag != PV_NONE) ? parse_dtype(p[3]) : dt;
  double fstart = np_to_double_any(start), fstop = np_to_double_any(stop), fstep = np_to_double_any(step);
  if (fstep == 0) pyrt_raise("ZeroDivisionError", "division by zero");
  int64_t len;
  if (dt == NPD_INT) {
    int64_t s = pyrt_index(start), e = pyrt_index(stop), st = pyrt_index(step);
    int64_t d = e - s;
    len = st > 0 ? (d > 0 ? (d + st - 1) / st : 0) : (d < 0 ? (-d + (-st) - 1) / (-st) : 0);
    NdArray *r = nd_new(NPD_INT, 1, &len);
    for (int64_t i = 0; i < len; ++i) r->data[i].i = s + i * st;
    return outdt == NPD_INT ? r : nd_astype(r, outdt);
  }
  double l = ceil((fstop - fstart) / fstep);
  len = l > 0 ? (int64_t)l : 0;
  NdArray *r = nd_new(NPD_FLOAT, 1, &len);
  if (len > 0) r->data[0].f = fstart;
  if (len > 1) {
    double next = fstart + fstep, delta = next - fstart;
    r->data[1].f = next;
    for (int64_t i = 2; i < len; ++i) r->data[i].f = fstart + (double)i * delta;
  }
  return outdt == NPD_FLOAT ? r : nd_astype(r, outdt);
}

static void linspace(PV *dst, const Args *args) {
  static const char *const names[] = {"start", "stop", "num", "endpoint", "retstep", "dtype", "axis"};
  PV *p[7];
  bind_args("linspace", args, names, 7, 2, p);
  if ((p[0]->tag == PV_NDARRAY || pyrt_is_seq(p[0])) || (p[1]->tag == PV_NDARRAY || pyrt_is_seq(p[1]))) {
    not_lowered("np.linspace with array bounds");
  }
  int64_t num = p[2] ? pyrt_index(p[2]) : 50;
  if (num < 0) pyrt_raise("ValueError", "Number of samples, %lld, must be non-negative.", (long long)num);
  int endpoint = p[3] ? pyrt_truth(p[3]) : 1;
  double start = np_to_double_any(p[0]), stop = np_to_double_any(p[1]);
  int64_t div = endpoint ? num - 1 : num;
  double delta = stop - start, step;
  NdArray *y = nd_new(NPD_FLOAT, 1, &num);
  for (int64_t i = 0; i < num; ++i) y->data[i].f = (double)i;
  if (div > 0) {
    step = delta / (double)div;
    if (step == 0) {
      for (int64_t i = 0; i < num; ++i) y->data[i].f = y->data[i].f / (double)div * delta;
    } else {
      for (int64_t i = 0; i < num; ++i) y->data[i].f = y->data[i].f * step;
    }
  } else {
    step = NAN;
    for (int64_t i = 0; i < num; ++i) y->data[i].f = y->data[i].f * delta;
  }
  for (int64_t i = 0; i < num; ++i) y->data[i].f += start;
  if (endpoint && num > 1) y->data[num - 1].f = stop;
  if (p[5] && p[5]->tag != PV_NONE) {
    int dt = parse_dtype(p[5]);
    if (dt == NPD_INT) {
      for (int64_t i = 0; i < num; ++i) y->data[i].f = floor(y->data[i].f);
    }
    y = nd_astype(y, dt);
  }
  if (p[4] && pyrt_truth(p[4])) {
    PyTuple *t = new_tuple(2);
    set_nd(&t->items[0], y);
    set_scalar_f(&t->items[1], step);
    set_tuple(dst, t);
    return;
  }
  set_nd(dst, y);
}

static void call_other(PV *dst, int code, const char *fname, const Args *args) {
  PV *p[8];
  switch (code) {
    case F_ARRAY:
    case F_ASARRAY: {
      static const char *const names[] = {"object", "dtype", "copy", "order", "subok", "ndmin"};
      bind_args(fname, args, names, 6, 1, p);
      int dt = p[1] ? parse_dtype(p[1]) : -1;
      if (code == F_ASARRAY && p[0]->tag == PV_NDARRAY && (dt < 0 || dt == ((NdArray *)ptr_of(p[0]))->dtype)) {
        *dst = *p[0];
        return;
      }
      NdArray *a = array_from(p[0], dt);
      if (p[5]) {
        int64_t nmin = pyrt_index(p[5]);
        while (a->ndim < nmin) a = nd_expand(a, 0);
      }
      set_nd(dst, a);
      return;
    }
    case F_ZEROS:
    case F_ONES:
    case F_EMPTY: {
      static const char *const names[] = {"shape", "dtype", "order"};
      bind_args(fname, args, names, 3, 1, p);
      int64_t shape[NP_MAXDIM];
      int nd = parse_shape(p[0], shape);
      int dt = p[1] && p[1]->tag != PV_NONE ? parse_dtype(p[1]) : NPD_FLOAT;
      NdArray *r = nd_new(dt, nd, shape);
      if (code == F_ONES) {
        for (int64_t i = 0; i < r->size; ++i) {
          if (dt == NPD_FLOAT) r->data[i].f = 1.0;
          else r->data[i].i = 1;
        }
      }
      set_nd(dst, r);
      return;
    }
    case F_FULL: {
      static const char *const names[] = {"shape", "fill_value", "dtype", "order"};
      bind_args(fname, args, names, 4, 2, p);
      int64_t shape[NP_MAXDIM];
      int nd = parse_shape(p[0], shape);
      int dt = p[2] && p[2]->tag != PV_NONE ? parse_dtype(p[2]) : dtype_of_fill(p[1]);
      set_nd(dst, filled(dt, nd, shape, p[1]));
      return;
    }
    case F_ZEROS_LIKE:
    case F_ONES_LIKE:
    case F_EMPTY_LIKE:
    case F_FULL_LIKE: {
      static const char *const names1[] = {"a", "dtype", "order", "subok", "shape"};
      static const char *const names2[] = {"a", "fill_value", "dtype", "order", "subok", "shape"};
      int full = code == F_FULL_LIKE;
      bind_args(fname, args, full ? names2 : names1, full ? 6 : 5, full ? 2 : 1, p);
      NdArray *a = as_array(p[0], NULL);
      const PV *dtv = p[full ? 2 : 1];
      int dt = dtv && dtv->tag != PV_NONE ? parse_dtype(dtv) : a->dtype;
      PV fill;
      if (full) fill = *p[1];
      else set_int(&fill, code == F_ONES_LIKE);
      NdArray *r = filled(dt, a->ndim, a->shape, &fill);
      set_result(dst, r);
      if (a->ndim == 0) set_nd(dst, r);
      return;
    }
    case F_ARANGE: set_nd(dst, nd_arange(args)); return;
    case F_LINSPACE: linspace(dst, args); return;
    case F_EYE:
    case F_IDENTITY: {
      static const char *const names_eye[] = {"N", "M", "k", "dtype", "order"};
      static const char *const names_id[] = {"n", "dtype"};
      if (code == F_EYE) bind_args(fname, args, names_eye, 5, 1, p);
      else {
        bind_args(fname, args, names_id, 2, 1, p);
        p[3] = p[1];
        p[1] = p[2] = NULL;
      }
      int64_t shape[2];
      shape[0] = pyrt_index(p[0]);
      shape[1] = p[1] && p[1]->tag != PV_NONE ? pyrt_index(p[1]) : shape[0];
      int64_t k = p[2] ? pyrt_index(p[2]) : 0;
      int dt = p[3] && p[3]->tag != PV_NONE ? parse_dtype(p[3]) : NPD_FLOAT;
      NdArray *r = nd_new(dt, 2, shape);
      for (int64_t i = 0; i < shape[0]; ++i) {
        int64_t j = i + k;
        if (j < 0 || j >= shape[1]) continue;
        if (dt == NPD_FLOAT) r->data[i * shape[1] + j].f = 1.0;
        else r->data[i * shape[1] + j].i = 1;
      }
      set_nd(dst, r);
      return;
    }
    case F_DIAG: {
      static const char *const names[] = {"v", "k"};
      bind_args(fname, args, names, 2, 1, p);
      NdArray *v = as_array(p[0], NULL);
      int64_t k = p[1] ? pyrt_index(p[1]) : 0;
      if (v->ndim == 1) {
        int64_t n = v->shape[0] + (k < 0 ? -k : k);
        int64_t shape[2] = {n, n};
        NdArray *r = nd_new(v->dtype, 2, shape);
        for (int64_t i = 0; i < v->shape[0]; ++i) {
          int64_t row = k >= 0 ? i : i - k, col = k >= 0 ? i + k : i;
          r->data[row * n + col] = *nd_cell(v, i);
        }
        set_nd(dst, r);
      } else if (v->ndim == 2) {
        int64_t r0 = k >= 0 ? 0 : -k, c0 = k >= 0 ? k : 0;
        int64_t n = 0;
        while (r0 + n < v->shape[0] && c0 + n < v->shape[1]) ++n;
        NdArray *r = nd_new(v->dtype, 1, &n);
        for (int64_t i = 0; i < n; ++i) r->data[i] = v->data[(r0 + i) * v->strides[0] + (c0 + i) * v->strides[1]];
        set_nd(dst, r);
      } else {
        pyrt_raise("ValueError", "Input must be 1- or 2-d.");
      }
      return;
    }
    case F_SUM:
    case F_PROD:
    case F_MIN:
    case F_MAX:
    case F_ALL:
    case F_ANY: {
      static const char *const names[] = {"a", "axis", "dtype", "out", "keepdims", "initial", "where"};
      static const char *const names_mm[] = {"a", "axis", "out", "keepdims", "initial", "where"};
      static const char *const names_aa[] = {"a", "axis", "out", "keepdims", "where"};
      int op = code == F_SUM ? R_SUM : code == F_PROD ? R_PROD : code == F_MIN ? R_MIN : code == F_MAX ? R_MAX
               : code == F_ALL ? R_ALL : R_ANY;
      if (op == R_SUM || op == R_PROD) {
        bind_args(fname, args, names, 7, 1, p);
        if (p[3] || p[5] || p[6]) not_lowered("out=, initial= or where= in a reduction");
        reduction(dst, op, p[0], p[1], p[4], p[2]);
      } else if (op == R_MIN || op == R_MAX) {
        bind_args(fname, args, names_mm, 6, 1, p);
        if (p[2] || p[4] || p[5]) not_lowered("out=, initial= or where= in a reduction");
        reduction(dst, op, p[0], p[1], p[3], NULL);
      } else {
        bind_args(fname, args, names_aa, 5, 1, p);
        if (p[2] || p[4]) not_lowered("out= or where= in a reduction");
        reduction(dst, op, p[0], p[1], p[3], NULL);
      }
      return;
    }
    case F_MEAN:
    case F_STD:
    case F_VAR: {
      static const char *const names[] = {"a", "axis", "dtype", "out", "ddof", "keepdims", "where"};
      bind_args(fname, args, names, 7, 1, p);
      if (p[3] || p[6]) not_lowered("out= or where= in a reduction");
      if (code == F_MEAN && p[4]) pyrt_raise("TypeError", "mean() got an unexpected keyword argument 'ddof'");
      if (p[2] && p[2]->tag != PV_NONE && parse_dtype(p[2]) != NPD_FLOAT) not_lowered("a mean in another dtype than float64");
      NdArray *a = as_array(p[0], NULL);
      int red[NP_MAXDIM];
      parse_axes(p[1], a->ndim, red);
      int keep = opt_bool(p[5]);
      if (code == F_MEAN) set_result(dst, nd_mean(a, red, keep));
      else set_result(dst, nd_var(a, red, keep, p[4] ? pyrt_index(p[4]) : 0, code == F_STD));
      return;
    }
    case F_ARGMIN:
    case F_ARGMAX: {
      static const char *const names[] = {"a", "axis", "out", "keepdims"};
      bind_args(fname, args, names, 4, 1, p);
      if (p[2]) not_lowered("out= in argmin/argmax");
      argreduce(dst, code == F_ARGMIN ? R_ARGMIN : R_ARGMAX, p[0], p[1], p[3]);
      return;
    }
    case F_CUMSUM:
    case F_CUMPROD: {
      static const char *const names[] = {"a", "axis", "dtype", "out"};
      bind_args(fname, args, names, 4, 1, p);
      if (p[2] || p[3]) not_lowered("dtype= or out= in cumsum/cumprod");
      set_nd(dst, nd_cumulate(code == F_CUMSUM ? R_SUM : R_PROD, as_array(p[0], NULL), p[1]));
      return;
    }
    case F_COUNT_NONZERO: {
      static const char *const names[] = {"a", "axis", "keepdims"};
      bind_args(fname, args, names, 3, 1, p);
      NdArray *a = as_array(p[0], NULL);
      int red[NP_MAXDIM];
      parse_axes(p[1], a->ndim, red);
      NdArray *r = nd_reduce(R_COUNT, a, red, opt_bool(p[2]), NPD_INT);
      if (r->ndim == 0 && (!p[1] || p[1]->tag == PV_NONE)) set_int(dst, r->data[0].i);   /* a Python int, as numpy's */
      else set_result(dst, r);
      return;
    }
    case F_MEDIAN: {
      static const char *const names[] = {"a", "axis", "out", "overwrite_input", "keepdims"};
      bind_args(fname, args, names, 5, 1, p);
      if (p[2] || (p[1] && p[1]->tag != PV_NONE) || p[4]) not_lowered("np.median with axis=, out= or keepdims=");
      NdArray *s = nd_sort(as_array(p[0], NULL), NULL, 0);
      NdArray *flat = nd_ravel(s);
      int64_t n = flat->size;
      if (n == 0) pyrt_raise("IndexError", "index -1 is out of bounds for axis 0 with size 0");
      if (flat->dtype == NPD_FLOAT && isnan(flat->data[n - 1].f)) {
        set_scalar_f(dst, NAN);
        return;
      }
      /* the middle one or two, then their mean, as numpy's mean of the partition */
      int64_t lo = (n - 1) / 2, cnt = n % 2 ? 1 : 2;
      NdArray *mid = nd_new(flat->dtype, 1, &cnt);
      for (int64_t i = 0; i < cnt; ++i) mid->data[i] = flat->data[lo + i];
      int red[1] = {1};
      set_result(dst, nd_mean(mid, red, 0));
      return;
    }
    case F_WHERE: {
      static const char *const names[] = {"condition", "x", "y"};
      bind_args(fname, args, names, 3, 1, p);
      NdArray *c = as_array(p[0], NULL);
      if (!p[1] && !p[2]) {
        nonzero(dst, c);
        return;
      }
      if (!p[1] || !p[2]) pyrt_raise("ValueError", "either both or neither of x and y should be given");
      NdArray *x = as_array(p[1], NULL), *y = as_array(p[2], NULL);
      NdArray *ops[4] = {NULL, c, x, y};
      int64_t shape[NP_MAXDIM];
      int nd = broadcast_shape(3, ops + 1, shape);
      int dt = x->dtype > y->dtype ? x->dtype : y->dtype;
      NdArray *r = nd_new(dt, nd, shape);
      ops[0] = r;
      NpIter it;
      iter_init(&it, nd, shape, 4, ops);
      for (int64_t i = 0; i < r->size; ++i, iter_next(&it)) {
        int t = c->dtype == NPD_FLOAT ? it.p[1]->f != 0 : it.p[1]->i != 0;
        cell_store(dt, it.p[0], t ? x->dtype : y->dtype, t ? it.p[2] : it.p[3]);
      }
      set_result(dst, r);
      return;
    }
    case F_CLIP: {
      static const char *const names[] = {"a", "a_min", "a_max", "out"};
      bind_args(fname, args, names, 4, 1, p);
      if (p[3]) not_lowered("out= in np.clip");
      const PV *lo = p[1] && p[1]->tag != PV_NONE ? p[1] : NULL, *hi = p[2] && p[2]->tag != PV_NONE ? p[2] : NULL;
      if (!lo && !hi) pyrt_raise("ValueError", "One of max or min must be given");
      NdArray *a = as_array(p[0], NULL);
      /* the result dtype is that of all three operands (numpy's clip ufunc), the bounds applied as maximum then minimum */
      int dt = a->dtype;
      if (lo) {
        NdArray *l = as_array(lo, NULL);
        if (l->dtype > dt) dt = l->dtype;
      }
      if (hi) {
        NdArray *h = as_array(hi, NULL);
        if (h->dtype > dt) dt = h->dtype;
      }
      NdArray *r = a->dtype == dt ? a : nd_astype(a, dt);
      if (lo) r = nd_binop(OP_MAXIMUM, r, as_array(lo, NULL), NULL);
      if (hi) r = nd_binop(OP_MINIMUM, r, as_array(hi, NULL), NULL);
      if (r->dtype != dt) r = nd_astype(r, dt);
      set_result(dst, r);
      return;
    }
    case F_DOT:
    case F_MATMUL: {
      static const char *const names[] = {"a", "b", "out"};
      bind_args(fname, args, names, 3, 2, p);
      if (p[2]) not_lowered("out= in dot/matmul");
      PV a = *p[0], b = *p[1];
      if (code == F_MATMUL) np_binop(OP_MATMUL, dst, &a, &b);
      else set_result(dst, nd_dot(as_array(&a, NULL), as_array(&b, NULL)));
      return;
    }
    case F_OUTER: {
      static const char *const names[] = {"a", "b", "out"};
      bind_args(fname, args, names, 3, 2, p);
      NdArray *a = nd_ravel(as_array(p[0], NULL)), *b = nd_ravel(as_array(p[1], NULL));
      NdArray *ac = nd_reshape(a, 2, (int64_t[2]){a->size, 1});
      NdArray *bc = nd_reshape(b, 2, (int64_t[2]){1, b->size});
      set_nd(dst, nd_binop(OP_MUL, ac, bc, NULL));
      return;
    }
    case F_TRACE: {
      static const char *const names[] = {"a", "offset"};
      bind_args(fname, args, names, 2, 1, p);
      NdArray *a = as_array(p[0], NULL);
      if (a->ndim != 2) not_lowered("np.trace of an array that is not 2-d");
      int64_t k = p[1] ? pyrt_index(p[1]) : 0;
      int dt = sum_dtype(a->dtype);
      NpCell acc;
      acc.i = 0;
      if (dt == NPD_FLOAT) acc.f = 0;
      for (int64_t i = 0; i < a->shape[0]; ++i) {
        int64_t j = i + k;
        if (j < 0 || j >= a->shape[1]) continue;
        const NpCell *c = a->data + i * a->strides[0] + j * a->strides[1];
        if (dt == NPD_FLOAT) acc.f += c->f;
        else acc.i = (int64_t)((uint64_t)acc.i + (uint64_t)c->i);
      }
      set_scalar(dst, dt, acc);
      return;
    }
    case F_TRANSPOSE: {
      static const char *const names[] = {"a", "axes"};
      bind_args(fname, args, names, 2, 1, p);
      set_nd(dst, nd_transpose_axes(as_array(p[0], NULL), p[1]));
      return;
    }
    case F_RESHAPE: {
      static const char *const names[] = {"a", "shape", "order", "newshape", "copy"};
      bind_args(fname, args, names, 5, 1, p);
      const PV *sh = p[1] ? p[1] : p[3];
      if (!sh) pyrt_raise("TypeError", "reshape() missing 1 required positional argument: 'shape'");
      int64_t shape[NP_MAXDIM];
      int nd = parse_shape(sh, shape);
      set_nd(dst, nd_reshape(as_array(p[0], NULL), nd, shape));
      return;
    }
    case F_RAVEL: {
      static const char *const names[] = {"a", "order"};
      bind_args(fname, args, names, 2, 1, p);
      set_nd(dst, nd_ravel(as_array(p[0], NULL)));
      return;
    }
    case F_CONCATENATE:
    case F_STACK:
    case F_VSTACK:
    case F_HSTACK: {
      static const char *const names[] = {"arrays", "axis", "out", "dtype", "casting"};
      bind_args(fname, args, names, 5, 1, p);
      if (p[2] || p[3] || p[4]) not_lowered("out=, dtype= or casting= in concatenate/stack");
      int64_t n;
      NdArray **arrs = seq_arrays(p[0], &n);
      if (code == F_CONCATENATE) {
        PV zero;
        set_int(&zero, 0);
        set_nd(dst, nd_concat(arrs, n, p[1] ? p[1] : &zero));
      } else if (code == F_STACK) {
        set_nd(dst, nd_stack(arrs, n, p[1]));
      } else if (code == F_VSTACK) {
        for (int64_t i = 0; i < n; ++i) arrs[i] = atleast(arrs[i], 2);
        set_nd(dst, nd_concat(arrs, n, NULL));
      } else {
        for (int64_t i = 0; i < n; ++i) arrs[i] = atleast(arrs[i], 1);
        PV ax;
        set_int(&ax, n > 0 && arrs[0]->ndim == 1 ? 0 : 1);
        set_nd(dst, nd_concat(arrs, n, &ax));
      }
      return;
    }
    case F_EXPAND_DIMS: {
      static const char *const names[] = {"a", "axis"};
      bind_args(fname, args, names, 2, 2, p);
      if (pyrt_is_seq(p[1])) not_lowered("np.expand_dims with a tuple of axes");
      set_nd(dst, nd_expand(as_array(p[0], NULL), pyrt_index(p[1])));
      return;
    }
    case F_SQUEEZE: {
      static const char *const names[] = {"a", "axis"};
      bind_args(fname, args, names, 2, 1, p);
      set_result(dst, nd_squeeze(as_array(p[0], NULL), p[1]));
      if (dst->tag == PV_NPSCALAR) set_nd(dst, nd_squeeze(as_array(p[0], NULL), p[1]));
      return;
    }
    case F_SWAPAXES: {
      static const char *const names[] = {"a", "axis1", "axis2"};
      bind_args(fname, args, names, 3, 3, p);
      NdArray *a = as_array(p[0], NULL);
      int perm[NP_MAXDIM];
      for (int k = 0; k < a->ndim; ++k) perm[k] = k;
      int i = norm_axis(pyrt_index(p[1]), a->ndim), j = norm_axis(pyrt_index(p[2]), a->ndim);
      perm[i] = j;
      perm[j] = i;
      set_nd(dst, nd_transpose(a, perm));
      return;
    }
    case F_FLIP: {
      static const char *const names[] = {"m", "axis"};
      bind_args(fname, args, names, 2, 1, p);
      set_nd(dst, nd_flip(as_array(p[0], NULL), p[1]));
      return;
    }
    case F_COPY: {
      static const char *const names[] = {"a", "order", "subok"};
      bind_args(fname, args, names, 3, 1, p);
      set_nd(dst, nd_copy(as_array(p[0], NULL)));
      return;
    }
    case F_SORT:
    case F_ARGSORT: {
      static const char *const names[] = {"a", "axis", "kind", "order", "stable"};
      bind_args(fname, args, names, 5, 1, p);
      PV m1;
      set_int(&m1, -1);
      set_nd(dst, nd_sort(as_array(p[0], NULL), p[1] ? p[1] : &m1, code == F_ARGSORT));
      return;
    }
    case F_UNIQUE: {
      static const char *const names[] = {"ar", "return_index", "return_inverse", "return_counts", "axis", "equal_nan"};
      bind_args(fname, args, names, 6, 1, p);
      if (opt_bool(p[1]) || opt_bool(p[2]) || opt_bool(p[3]) || (p[4] && p[4]->tag != PV_NONE)) {
        not_lowered("np.unique with return_index, return_inverse, return_counts or axis");
      }
      NdArray *s = nd_sort(as_array(p[0], NULL), NULL, 0);
      int64_t n = 0;
      NdArray *r = nd_new(s->dtype, 1, &s->size);
      for (int64_t i = 0; i < s->size; ++i) {
        const NpCell *c = &s->data[i];
        if (n > 0) {
          const NpCell *prev = &r->data[n - 1];
          int same = s->dtype == NPD_FLOAT ? (c->f == prev->f || (isnan(c->f) && isnan(prev->f))) : c->i == prev->i;
          if (same) continue;
        }
        r->data[n++] = *c;
      }
      r->shape[0] = n;
      nd_fix_size(r);
      set_nd(dst, r);
      return;
    }
    case F_NONZERO: {
      static const char *const names[] = {"a"};
      bind_args(fname, args, names, 1, 1, p);
      nonzero(dst, as_array(p[0], NULL));
      return;
    }
    case F_ALLCLOSE:
    case F_ISCLOSE: {
      static const char *const names[] = {"a", "b", "rtol", "atol", "equal_nan"};
      bind_args(fname, args, names, 5, 2, p);
      NdArray *r = nd_isclose(p[0], p[1], p[2], p[3], p[4]);
      if (code == F_ALLCLOSE) set_bool(dst, nd_all(r));
      else set_result(dst, r);
      return;
    }
    case F_ARRAY_EQUAL: {
      static const char *const names[] = {"a1", "a2", "equal_nan"};
      bind_args(fname, args, names, 3, 2, p);
      NdArray *a = as_array(p[0], NULL), *b = as_array(p[1], NULL);
      int same = a->ndim == b->ndim;
      for (int k = 0; same && k < a->ndim; ++k) same = a->shape[k] == b->shape[k];
      if (same) same = nd_all(nd_binop(OP_EQ, a, b, NULL));
      set_bool(dst, same);
      return;
    }
    case F_ROUND: {
      static const char *const names[] = {"a", "decimals", "out"};
      bind_args(fname, args, names, 3, 1, p);
      if (p[2]) not_lowered("out= in np.round");
      set_result(dst, nd_round(as_array(p[0], NULL), p[1] ? pyrt_index(p[1]) : 0));
      return;
    }
    case F_SHAPE:
    case F_NDIM:
    case F_SIZE: {
      static const char *const names[] = {"a", "axis"};
      bind_args(fname, args, names, code == F_SIZE ? 2 : 1, 1, p);
      NdArray *a = as_array(p[0], NULL);
      if (code == F_NDIM) set_int(dst, a->ndim);
      else if (code == F_SIZE) set_int(dst, p[1] && p[1]->tag != PV_NONE ? a->shape[norm_axis(pyrt_index(p[1]), a->ndim)] : a->size);
      else {
        PyTuple *t = new_tuple(a->ndim);
        for (int k = 0; k < a->ndim; ++k) set_int(&t->items[k], a->shape[k]);
        set_tuple(dst, t);
      }
      return;
    }
    case F_ATLEAST_1D:
    case F_ATLEAST_2D: {
      no_kwargs(fname, args);
      if (args->npos != 1) not_lowered("atleast_1d/atleast_2d of several arrays");
      set_nd(dst, atleast(as_array(&args->pos[0], NULL), code == F_ATLEAST_1D ? 1 : 2));
      return;
    }
    case F_NORM: {
      static const char *const names[] = {"x", "ord", "axis", "keepdims"};
      bind_args(fname, args, names, 4, 1, p);
      if ((p[1] && p[1]->tag != PV_NONE) || (p[2] && p[2]->tag != PV_NONE) || opt_bool(p[3])) {
        not_lowered("numpy.linalg.norm with ord=, axis= or keepdims=");
      }
      linalg_norm(dst, p[0]);
      return;
    }
    case F_DET:
    case F_INV: {
      static const char *const names[] = {"a"};
      bind_args(fname, args, names, 1, 1, p);
      if (code == F_DET) linalg_det(dst, p[0]);
      else linalg_inv(dst, p[0]);
      return;
    }
    case F_SOLVE: {
      static const char *const names[] = {"a", "b"};
      bind_args(fname, args, names, 2, 2, p);
      linalg_solve(dst, p[0], p[1]);
      return;
    }
    default: pyrt_raise("SystemError", "unknown numpy function");
  }
}

static void call_random_func(PV *dst, int64_t k, const Args *args);
static int random_module_attr(PV *dst, const char *name);
static int rng_has_method(const char *name);
static void rng_call_method(PV *dst, const char *name, const PV *self, const Args *args);

void np_call_func(PV *dst, int64_t id, const Args *args) {
  if (id >= NFUNCS) {
    call_random_func(dst, id - NFUNCS, args);
    return;
  }
  const NpFunc *f = &funcs[id];
  if (f->kind == K_OTHER) {
    call_other(dst, f->code, f->name, args);
    return;
  }
  if (args->nkw) not_lowered("keyword arguments to a ufunc");
  int n = f->kind == K_UNARY ? 1 : 2;
  if (args->npos != n) {
    pyrt_raise("TypeError", "%s() takes from %d to %d positional arguments but %ld were given", f->name, n, n + 1, args->npos);
  }
  if (f->kind == K_UNARY) set_result(dst, nd_unop(f->code, as_array(&args->pos[0], NULL)));
  else np_binary(f->code, dst, &args->pos[0], &args->pos[1]);
}

/* np.float64(x), np.int64(x), np.bool_(x): a scalar, or an array of that dtype for an array. */
void np_call_dtype(PV *dst, const PV *dt, const Args *args) {
  if (dt->b) pyrt_raise("TypeError", "'numpy.dtypes' object is not callable");
  int d = parse_dtype(dt);
  no_kwargs(dtype_names[d], args);
  if (args->npos > 1) pyrt_raise("TypeError", "%s() takes at most 1 argument (%ld given)", dtype_names[d], args->npos);
  NpCell c;
  c.i = 0;
  if (args->npos == 0) {
    set_scalar(dst, d, c);
    return;
  }
  const PV *v = &args->pos[0];
  if (v->tag == PV_STR) {
    /* the text as int() or float() reads it */
    PV base[3];
    pyrt_builtin(&base[0], d == NPD_INT ? "int" : "float");
    base[1].tag = PV_UNBOUND;
    base[2] = *v;
    pyrt_call(base, 1);
    set_scalar(dst, d, nd_astype(as_array(&base[0], NULL), d)->data[0]);
    return;
  }
  NdArray *a = as_array(v, NULL);
  NdArray *r = nd_astype(a, d);
  set_result(dst, r);
}

/* ---- attributes and methods ---- */

static void set_shape_tuple(PV *dst, const NdArray *a) {
  PyTuple *t = new_tuple(a->ndim);
  for (int k = 0; k < a->ndim; ++k) set_int(&t->items[k], a->shape[k]);
  set_tuple(dst, t);
}

int np_getattr(PV *dst, const PV *obj, const char *name) {
  if (obj->tag == PV_DTYPE) {
    if (!obj->b) return 0;
    if (!strcmp(name, "name")) {
      const char *n = dtype_names[obj->a];
      set_str(dst, n, strlen(n));
      return 1;
    }
    if (!strcmp(name, "itemsize")) {
      set_int(dst, obj->a == NPD_BOOL ? 1 : 8);
      return 1;
    }
    return 0;
  }
  if (!np_is_np(obj)) return 0;
  NdArray *a = as_array(obj, NULL);
  if (!strcmp(name, "shape")) set_shape_tuple(dst, a);
  else if (!strcmp(name, "ndim")) set_int(dst, a->ndim);
  else if (!strcmp(name, "size")) set_int(dst, a->size);
  else if (!strcmp(name, "dtype")) set_dtype(dst, a->dtype, 1);
  else if (!strcmp(name, "itemsize")) set_int(dst, a->dtype == NPD_BOOL ? 1 : 8);
  else if (!strcmp(name, "nbytes")) set_int(dst, a->size * (a->dtype == NPD_BOOL ? 1 : 8));
  else if (!strcmp(name, "T")) {
    if (obj->tag == PV_NPSCALAR) *dst = *obj;
    else set_nd(dst, nd_T(a));
  } else return 0;
  return 1;
}

static const char *const array_methods[] = {
  "sum", "prod", "mean", "std", "var", "min", "max", "argmin", "argmax", "all", "any", "cumsum", "cumprod", "clip",
  "round", "dot", "trace", "nonzero", "squeeze", "swapaxes", "copy", "transpose", "reshape", "flatten", "ravel", "astype",
  "tolist", "item", "fill", "sort", "argsort"};
enum { NMETHODS = sizeof array_methods / sizeof array_methods[0] };

int np_has_method(const PV *obj, const char *name) {
  if (obj->tag == PV_RNG) return rng_has_method(name);
  if (!np_is_np(obj)) return 0;
  for (int k = 0; k < NMETHODS; ++k) {
    if (!strcmp(array_methods[k], name)) return 1;
  }
  return 0;
}

/* The method's call as the numpy function's, with self as the first argument. */
static void as_function(PV *dst, const char *fname, const PV *self, const Args *a) {
  int id = -1;
  for (int k = 0; k < NFUNCS; ++k) {
    if (funcs[k].module == PYMOD_NUMPY && !strcmp(funcs[k].name, fname)) id = k;
  }
  PV *pos = pyrt_alloc((size_t)(a->npos + a->nkw + 1) * sizeof(PV));
  pos[0] = *self;
  for (long i = 0; i < a->npos; ++i) pos[i + 1] = a->pos[i];
  for (long i = 0; i < a->nkw; ++i) pos[a->npos + 1 + i] = a->kwv[i];
  Args b = {pos, a->npos + 1, pos + a->npos + 1, a->kwn, a->nkw};
  np_call_func(dst, id, &b);
  free(pos);
}

/* The shape a method takes as *args or as one tuple (a.reshape(2, 3), a.reshape((2, 3))). */
static int vararg_shape(const Args *a, int64_t *shape) {
  if (a->npos == 1 && (pyrt_is_seq(&a->pos[0]) || a->pos[0].tag == PV_NONE)) {
    if (a->pos[0].tag == PV_NONE) return -1;
    return parse_shape(&a->pos[0], shape);
  }
  if (a->npos > NP_MAXDIM) pyrt_raise("ValueError", "too many dimensions");
  for (long i = 0; i < a->npos; ++i) shape[i] = pyrt_index(&a->pos[i]);
  return (int)a->npos;
}

void np_call_method(PV *dst, const char *name, const PV *self, const Args *a) {
  if (self->tag == PV_RNG) {
    rng_call_method(dst, name, self, a);
    return;
  }
  NdArray *arr = as_array(self, NULL);
  if (!strcmp(name, "min") || !strcmp(name, "max") || !strcmp(name, "sum") || !strcmp(name, "prod") ||
      !strcmp(name, "mean") || !strcmp(name, "std") || !strcmp(name, "var") || !strcmp(name, "argmin") ||
      !strcmp(name, "argmax") || !strcmp(name, "all") || !strcmp(name, "any") || !strcmp(name, "cumsum") ||
      !strcmp(name, "cumprod") || !strcmp(name, "clip") || !strcmp(name, "round") || !strcmp(name, "dot") ||
      !strcmp(name, "trace") || !strcmp(name, "nonzero") || !strcmp(name, "squeeze") || !strcmp(name, "swapaxes") ||
      !strcmp(name, "argsort")) {
    as_function(dst, name, self, a);
    return;
  }
  if (!strcmp(name, "copy")) {
    set_result(dst, nd_copy(arr));
    if (self->tag == PV_NDARRAY && arr->ndim == 0) set_nd(dst, nd_copy(arr));
    return;
  }
  if (!strcmp(name, "transpose")) {
    no_kwargs(name, a);
    if (a->npos == 0) {
      set_nd(dst, nd_T(arr));
      return;
    }
    int64_t ax[NP_MAXDIM];
    int n = vararg_shape(a, ax);
    if (n < 0) {
      set_nd(dst, nd_T(arr));
      return;
    }
    PyTuple *t = new_tuple(n);
    for (int k = 0; k < n; ++k) set_int(&t->items[k], ax[k]);
    PV tv;
    set_tuple(&tv, t);
    set_nd(dst, nd_transpose_axes(arr, &tv));
    return;
  }
  if (!strcmp(name, "reshape")) {
    if (a->nkw) not_lowered("keyword arguments to ndarray.reshape");
    int64_t shape[NP_MAXDIM];
    int n = vararg_shape(a, shape);
    if (n < 0) pyrt_raise("TypeError", "reshape() argument must be a tuple of ints");
    set_nd(dst, nd_reshape(arr, n, shape));
    return;
  }
  if (!strcmp(name, "flatten") || !strcmp(name, "ravel")) {
    int64_t n = arr->size;
    NdArray *src = !strcmp(name, "flatten") ? nd_copy(arr) : arr;
    set_nd(dst, nd_reshape(src, 1, &n));
    return;
  }
  if (!strcmp(name, "astype")) {
    static const char *const names[] = {"dtype", "order", "casting", "subok", "copy"};
    PV *p[5];
    bind_args(name, a, names, 5, 1, p);
    set_result(dst, nd_astype(arr, parse_dtype(p[0])));
    if (self->tag == PV_NDARRAY && arr->ndim == 0) set_nd(dst, nd_astype(arr, parse_dtype(p[0])));
    return;
  }
  if (!strcmp(name, "tolist")) {
    no_kwargs(name, a);
    tolist(dst, arr, 0, 0);
    return;
  }
  if (!strcmp(name, "item")) {
    no_kwargs(name, a);
    if (a->npos == 0) {
      if (arr->size != 1) pyrt_raise("ValueError", "can only convert an array of size 1 to a Python scalar");
      cell_to_py(dst, arr->dtype, nd_cell(arr, 0));
      return;
    }
    if (a->npos != 1) not_lowered("ndarray.item with several indices");
    int64_t i = pyrt_index(&a->pos[0]);
    if (i < 0) i += arr->size;
    if (i < 0 || i >= arr->size) pyrt_raise("IndexError", "index %lld is out of bounds for size %lld", (long long)pyrt_index(&a->pos[0]), (long long)arr->size);
    cell_to_py(dst, arr->dtype, nd_cell(arr, i));
    return;
  }
  if (!strcmp(name, "fill")) {
    no_kwargs(name, a);
    if (a->npos != 1) pyrt_raise("TypeError", "fill() takes exactly 1 argument (%ld given)", a->npos);
    if (self->tag != PV_NDARRAY) not_lowered("fill on a numpy scalar");
    nd_assign(arr, as_array(&a->pos[0], NULL));
    set_none(dst);
    return;
  }
  if (!strcmp(name, "sort")) {
    static const char *const names[] = {"axis", "kind", "order", "stable"};
    PV *p[4];
    bind_args(name, a, names, 4, 0, p);
    if (self->tag != PV_NDARRAY) not_lowered("sort on a numpy scalar");
    PV m1;
    set_int(&m1, -1);
    nd_assign(arr, nd_sort(arr, p[0] ? p[0] : &m1, 0));
    set_none(dst);
    return;
  }
  pyrt_raise("AttributeError", "'%s' object has no attribute '%s'", pyrt_type_name(self), name);
}

/* ---- the modules ---- */

int np_module_attr(PV *dst, int64_t module, const char *name) {
  if (module == PYMOD_RANDOM) return random_module_attr(dst, name);
  for (int k = 0; k < NFUNCS; ++k) {
    if (funcs[k].module == module && !strcmp(funcs[k].name, name)) {
      dst->tag = PV_NPFUNC;
      dst->a = k;
      dst->b = dst->c = 0;
      return 1;
    }
  }
  if (module != PYMOD_NUMPY) return 0;
  static const struct {
    const char *name;
    int dt;
  } types[] = {{"float64", NPD_FLOAT}, {"double", NPD_FLOAT}, {"int64", NPD_INT}, {"int_", NPD_INT}, {"intp", NPD_INT},
               {"bool_", NPD_BOOL},    {"bool", NPD_BOOL}};
  for (size_t k = 0; k < sizeof types / sizeof types[0]; ++k) {
    if (!strcmp(types[k].name, name)) {
      set_dtype(dst, types[k].dt, 0);
      return 1;
    }
  }
  for (int k = 0; k < NUNSUP; ++k) {
    if (!strcmp(unsupported_dtypes[k], name)) {
      set_dtype(dst, NPD_NTYPES + k, 0);
      return 1;
    }
  }
  if (!strcmp(name, "pi")) set_float(dst, 3.141592653589793);
  else if (!strcmp(name, "e")) set_float(dst, 2.718281828459045);
  else if (!strcmp(name, "inf")) set_float(dst, INFINITY);
  else if (!strcmp(name, "nan")) set_float(dst, NAN);
  else if (!strcmp(name, "newaxis")) set_none(dst);
  else if (!strcmp(name, "linalg") || !strcmp(name, "random")) {
    dst->tag = PV_MODULE;
    dst->a = name[0] == 'l' ? PYMOD_LINALG : PYMOD_RANDOM;
    dst->b = dst->c = 0;
  } else return 0;
  return 1;
}

/* ---- numpy.random ---- */

/* The legacy functions (np.random.rand, ...) share one RandomState, seeded from fresh entropy until np.random.seed. */
static NpRng legacy_rng;
static int legacy_ready;

static NpRng *legacy(void) {
  if (!legacy_ready) {
    rng_seed_entropy(&legacy_rng, RNG_MT19937);
    legacy_ready = 1;
  }
  return &legacy_rng;
}

/* size=None gives -1 (a scalar), else the shape's dimension count. */
static int size_shape(const PV *size, int64_t *shape) {
  if (!size || size->tag == PV_NONE) return -1;
  return parse_shape(size, shape);
}

static double scalar_param(const PV *v, const char *what) {
  if (v->tag == PV_NDARRAY && ((NdArray *)ptr_of(v))->ndim > 0) not_lowered(what);
  if (pyrt_is_seq(v)) not_lowered(what);
  return np_to_double_any(v);
}

static int64_t int_param(const PV *v, const char *what) {
  if (v->tag == PV_NDARRAY || pyrt_is_seq(v)) not_lowered(what);
  if (v->tag == PV_FLOAT || (v->tag == PV_NPSCALAR && v->b == NPD_FLOAT)) {
    pyrt_raise("TypeError", "'float' object cannot be interpreted as an integer");
  }
  return pyrt_index(v);
}

enum { D_UNIFORM01, D_GAUSS, D_NORMAL, D_UNIFORM };

/* Draws doubles: a Python float for size=None, else a float64 array. */
static void draw_doubles(PV *dst, NpRng *r, int gen, int dist, double p0, double p1, const PV *size) {
  int64_t shape[NP_MAXDIM];
  int nd = size_shape(size, shape);
  int64_t n = 1;
  NdArray *a = NULL;
  if (nd >= 0) {
    a = nd_new(NPD_FLOAT, nd, shape);
    n = a->size;
  }
  for (int64_t i = 0; i < n; ++i) {
    double x;
    switch (dist) {
      case D_UNIFORM01: x = rng_double(r); break;
      case D_GAUSS: x = gen ? rng_standard_normal(r) : rng_legacy_gauss(r); break;
      case D_NORMAL: x = p0 + p1 * (gen ? rng_standard_normal(r) : rng_legacy_gauss(r)); break;
      default: x = p0 + p1 * rng_double(r); break;
    }
    if (a) a->data[i].f = x;
    else set_float(dst, x);
  }
  if (a) set_nd(dst, a);
}

/* randint / integers: [low, high) or [low, high]; RandomState gives a Python int for size=None, Generator an int64 scalar. */
static void draw_ints(PV *dst, NpRng *r, int gen, const PV *lowv, const PV *highv, const PV *size, int endpoint) {
  int64_t low, high;
  if (!highv || highv->tag == PV_NONE) {
    low = 0;
    high = int_param(lowv, "an array bound in randint");
  } else {
    low = int_param(lowv, "an array bound in randint");
    high = int_param(highv, "an array bound in randint");
  }
  if (!endpoint) {
    if (high <= low) pyrt_raise("ValueError", (!highv || highv->tag == PV_NONE) ? "high <= 0" : "low >= high");
    high -= 1;
  } else if (high < low) {
    pyrt_raise("ValueError", "low > high");
  }
  uint64_t rng = (uint64_t)high - (uint64_t)low;
  int64_t shape[NP_MAXDIM];
  int nd = size_shape(size, shape);
  if (nd < 0) {
    int64_t v = (int64_t)((uint64_t)low + rng_bounded(r, rng, !gen));
    if (gen) {
      NpCell c;
      c.i = v;
      set_scalar(dst, NPD_INT, c);
    } else {
      set_int(dst, v);
    }
    return;
  }
  NdArray *a = nd_new(NPD_INT, nd, shape);
  for (int64_t i = 0; i < a->size; ++i) a->data[i].i = (int64_t)((uint64_t)low + rng_bounded(r, rng, !gen));
  set_nd(dst, a);
}

/* Swaps items i and j along axis 0 of an array (a whole row of an n-d array). */
static void swap_rows(NdArray *a, int64_t i, int64_t j) {
  if (a->ndim == 1) {
    NpCell *x = &a->data[i * a->strides[0]], *y = &a->data[j * a->strides[0]], t = *x;
    *x = *y;
    *y = t;
    return;
  }
  NdArray ri = *a, rj = *a;
  ri.ndim = rj.ndim = a->ndim - 1;
  for (int k = 0; k < a->ndim - 1; ++k) {
    ri.shape[k] = rj.shape[k] = a->shape[k + 1];
    ri.strides[k] = rj.strides[k] = a->strides[k + 1];
  }
  ri.data = a->data + i * a->strides[0];
  rj.data = a->data + j * a->strides[0];
  nd_fix_size(&ri);
  nd_fix_size(&rj);
  NdArray *tmp = nd_copy(&ri);
  nd_assign(&ri, &rj);
  nd_assign(&rj, tmp);
}

static void shuffle_value(NpRng *r, const PV *x) {
  if (x->tag == PV_LIST) {
    PyList *l = ptr_of(x);
    for (int64_t i = l->len - 1; i >= 1; --i) {
      int64_t j = (int64_t)rng_interval(r, (uint64_t)i);
      PV t = l->items[i];
      l->items[i] = l->items[j];
      l->items[j] = t;
    }
    return;
  }
  if (x->tag != PV_NDARRAY) not_lowered("shuffle of this kind of value");
  NdArray *a = ptr_of(x);
  if (a->ndim == 0) pyrt_raise("ValueError", "x must be an integer or at least 1-dimensional");
  if (a->size == 0) return;
  for (int64_t i = a->shape[0] - 1; i >= 1; --i) {
    int64_t j = (int64_t)rng_interval(r, (uint64_t)i);
    if (i != j) swap_rows(a, i, j);
  }
}

static void permutation(PV *dst, NpRng *r, const PV *x) {
  if (x->tag == PV_INT || x->tag == PV_BOOL || (x->tag == PV_NPSCALAR && x->b == NPD_INT)) {
    int64_t n = pyrt_index(x);
    int64_t shape[1] = {n < 0 ? 0 : n};
    NdArray *a = nd_new(NPD_INT, 1, shape);
    for (int64_t i = 0; i < shape[0]; ++i) a->data[i].i = i;
    PV v;
    set_nd(&v, a);
    shuffle_value(r, &v);
    *dst = v;
    return;
  }
  NdArray *a = nd_copy(as_array(x, NULL));
  if (a->ndim < 1) pyrt_raise("IndexError", "x must be an integer or at least 1-dimensional");
  PV v;
  set_nd(&v, a);
  if (a->ndim == 1) {
    shuffle_value(r, &v);
    *dst = v;
    return;
  }
  int64_t shape[1] = {a->shape[0]};
  NdArray *idx = nd_new(NPD_INT, 1, shape);
  for (int64_t i = 0; i < shape[0]; ++i) idx->data[i].i = i;
  PV iv;
  set_nd(&iv, idx);
  shuffle_value(r, &iv);
  np_getitem(dst, &v, &iv);
}

/* The first index whose cdf value is above u (searchsorted side='right'). */
static int64_t search_right(const double *cdf, int64_t n, double u) {
  int64_t lo = 0, hi = n;
  while (lo < hi) {
    int64_t mid = (lo + hi) / 2;
    if (cdf[mid] <= u) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

static void choice(PV *dst, NpRng *r, int gen, const Args *args) {
  static const char *const names[] = {"a", "size", "replace", "p", "axis", "shuffle"};
  PV *p[6] = {0};
  bind_args("choice", args, names, gen ? 6 : 4, 1, p);
  if (gen && p[4] && pyrt_index(p[4]) != 0) not_lowered("choice with an axis other than 0");
  int do_shuffle = gen ? (p[5] ? pyrt_truth(p[5]) : 1) : 1;
  int replace = p[2] ? pyrt_truth(p[2]) : 1;
  const PV *av = p[0];
  int a_is_int = av->tag == PV_INT || av->tag == PV_BOOL || (av->tag == PV_NPSCALAR && av->b == NPD_INT);
  NdArray *arr = NULL;
  int64_t pop;
  int64_t shape[NP_MAXDIM];
  int nd = size_shape(p[1], shape);
  int64_t size = 1;
  for (int k = 0; k < nd; ++k) size *= shape[k];
  if (a_is_int) {
    pop = pyrt_index(av);
    if (pop <= 0 && size != 0) pyrt_raise("ValueError", gen ? "a must be a positive integer unless no samples are taken" : "a must be greater than 0 unless no samples are taken");
  } else {
    if (av->tag == PV_FLOAT) pyrt_raise("ValueError", gen ? "a must be a sequence or an integer, not <class 'float'>" : "a must be 1-dimensional or an integer");
    arr = as_array(av, NULL);
    if (arr->ndim == 0) pyrt_raise("ValueError", gen ? "a must be a sequence or an integer, not <class 'numpy.ndarray'>" : "a must be 1-dimensional or an integer");
    if (!gen && arr->ndim != 1) pyrt_raise("ValueError", "a must be 1-dimensional");
    pop = arr->shape[0];
    if (pop == 0 && size != 0) pyrt_raise("ValueError", gen ? "a cannot be empty unless no samples are taken" : "'a' cannot be empty unless no samples are taken");
  }
  double *pr = NULL;
  if (p[3] && p[3]->tag != PV_NONE) {
    NdArray *pa = nd_contig(nd_astype(as_array(p[3], NULL), NPD_FLOAT));
    if (pa->ndim != 1) pyrt_raise("ValueError", gen ? "p must be 1-dimensional" : "'p' must be 1-dimensional");
    if (pa->size != pop) pyrt_raise("ValueError", gen ? "a and p must have same size" : "'a' and 'p' must have same size");
    pr = pyrt_alloc((size_t)(pop ? pop : 1) * sizeof(double));
    double s = 0, c = 0;   /* kahan_sum, as numpy checks it */
    for (int64_t i = 0; i < pop; ++i) {
      pr[i] = pa->data[i].f;
      double y = pr[i] - c, t = s + y;
      c = (t - s) - y;
      s = t;
    }
    if (isnan(s)) pyrt_raise("ValueError", gen ? "Probabilities contain NaN" : "probabilities contain NaN");
    for (int64_t i = 0; i < pop; ++i) {
      if (pr[i] < 0) pyrt_raise("ValueError", gen ? "Probabilities are not non-negative" : "probabilities are not non-negative");
    }
    if (fabs(s - 1.0) > 1.4901161193847656e-08) {
      pyrt_raise("ValueError", gen ? "Probabilities do not sum to 1. See Notes section of docstring for more information." : "probabilities do not sum to 1");
    }
  }
  int64_t n = nd < 0 ? 1 : size;
  int64_t *idx = pyrt_alloc((size_t)(n ? n : 1) * sizeof(int64_t));
  if (replace) {
    if (pr) {
      double *cdf = pyrt_alloc((size_t)(pop ? pop : 1) * sizeof(double));
      double acc = 0;
      for (int64_t i = 0; i < pop; ++i) cdf[i] = acc += pr[i];
      for (int64_t i = 0; i < pop; ++i) cdf[i] /= acc;
      for (int64_t i = 0; i < n; ++i) idx[i] = search_right(cdf, pop, rng_double(r));
    } else {
      for (int64_t i = 0; i < n; ++i) idx[i] = (int64_t)rng_bounded(r, (uint64_t)pop - 1, !gen);
    }
  } else {
    if (n > pop) {
      pyrt_raise("ValueError", gen ? "Cannot take a larger sample than population when replace is False" : "Cannot take a larger sample than population when 'replace=False'");
    }
    if (pr) {
      int64_t nz = 0;
      for (int64_t i = 0; i < pop; ++i) nz += pr[i] > 0;
      if (nz < n) pyrt_raise("ValueError", "Fewer non-zero entries in p than size");
      double *cdf = pyrt_alloc((size_t)(pop ? pop : 1) * sizeof(double));
      int64_t found = 0;
      while (found < n) {
        int64_t want = n - found;
        double *x = pyrt_alloc((size_t)want * sizeof(double));
        for (int64_t i = 0; i < want; ++i) x[i] = rng_double(r);
        for (int64_t i = 0; i < found; ++i) pr[idx[i]] = 0;
        double acc = 0;
        for (int64_t i = 0; i < pop; ++i) cdf[i] = acc += pr[i];
        for (int64_t i = 0; i < pop; ++i) cdf[i] /= acc;
        /* the distinct draws, in the order of their first appearance */
        int64_t start = found;
        for (int64_t i = 0; i < want; ++i) {
          int64_t v = search_right(cdf, pop, x[i]), seen = 0;
          for (int64_t q = start; q < found && !seen; ++q) seen = idx[q] == v;
          if (!seen) idx[found++] = v;
        }
        free(x);
      }
    } else if (!gen) {
      PV perm, pv;
      set_int(&pv, pop);
      permutation(&perm, r, &pv);
      NdArray *pa = ptr_of(&perm);
      for (int64_t i = 0; i < n; ++i) idx[i] = pa->data[i].i;
    } else if (pop > 10000 && n > pop / (do_shuffle ? 50 : 20)) {
      int64_t *all = pyrt_alloc((size_t)pop * sizeof(int64_t));
      for (int64_t i = 0; i < pop; ++i) all[i] = i;
      int64_t first = pop - n > 1 ? pop - n : 1;
      for (int64_t i = pop - 1; i >= first; --i) {
        int64_t j = (int64_t)rng_bounded(r, (uint64_t)i, 0), t = all[j];
        all[j] = all[i];
        all[i] = t;
      }
      for (int64_t i = 0; i < n; ++i) idx[i] = all[pop - n + i];
    } else {
      /* Floyd's algorithm with numpy's open-addressing set */
      uint64_t set_size = (uint64_t)(1.2 * (double)n);
      uint64_t mask = set_size;
      mask |= mask >> 1, mask |= mask >> 2, mask |= mask >> 4, mask |= mask >> 8, mask |= mask >> 16, mask |= mask >> 32;
      uint64_t *hs = pyrt_alloc((size_t)(mask + 1) * sizeof(uint64_t));
      for (uint64_t i = 0; i <= mask; ++i) hs[i] = UINT64_MAX;
      for (int64_t j = pop - n; j < pop; ++j) {
        uint64_t val = rng_bounded(r, (uint64_t)j, 0), loc = val & mask;
        while (hs[loc] != UINT64_MAX && hs[loc] != val) loc = (loc + 1) & mask;
        if (hs[loc] == UINT64_MAX) {
          hs[loc] = val;
          idx[j - pop + n] = (int64_t)val;
        } else {
          loc = (uint64_t)j & mask;
          while (hs[loc] != UINT64_MAX) loc = (loc + 1) & mask;
          hs[loc] = (uint64_t)j;
          idx[j - pop + n] = j;
        }
      }
      if (do_shuffle) {
        for (int64_t i = n - 1; i >= 1; --i) {
          int64_t j = (int64_t)rng_bounded(r, (uint64_t)i, 0), t = idx[j];
          idx[j] = idx[i];
          idx[i] = t;
        }
      }
    }
  }
  if (a_is_int) {
    if (nd < 0) {
      if (gen) {
        NpCell c;
        c.i = idx[0];
        set_scalar(dst, NPD_INT, c);
      } else {
        set_int(dst, idx[0]);
      }
      return;
    }
    NdArray *o = nd_new(NPD_INT, nd, shape);
    for (int64_t i = 0; i < n; ++i) o->data[i].i = idx[i];
    set_nd(dst, o);
    return;
  }
  PV av2, key;
  set_nd(&av2, arr);
  if (nd < 0) {
    set_int(&key, idx[0]);
  } else {
    NdArray *k = nd_new(NPD_INT, nd, shape);
    for (int64_t i = 0; i < n; ++i) k->data[i].i = idx[i];
    set_nd(&key, k);
  }
  np_getitem(dst, &av2, &key);
}

static void seed_generator(NpRng *r, const PV *seed) {
  if (!seed || seed->tag == PV_NONE) {
    rng_seed_entropy(r, RNG_PCG64);
    return;
  }
  if (seed->tag != PV_INT && seed->tag != PV_BOOL && !(seed->tag == PV_NPSCALAR && seed->b == NPD_INT)) {
    not_lowered("a seed other than an int");
  }
  int64_t s = pyrt_index(seed);
  if (s < 0) pyrt_raise("ValueError", "expected non-negative integer");
  uint32_t words[2];
  int n = 0;
  uint64_t u = (uint64_t)s;
  if (u == 0) words[n++] = 0;
  while (u) {
    words[n++] = (uint32_t)u;
    u >>= 32;
  }
  rng_seed_pcg(r, words, n);
}

enum { RF_SEED, RF_RAND, RF_RANDN, RF_RANDOM, RF_RANDINT, RF_UNIFORM, RF_NORMAL, RF_STD_NORMAL, RF_CHOICE, RF_SHUFFLE,
       RF_PERMUTATION, RF_DEFAULT_RNG, RF_INTEGERS };

/* A function of np.random (gen 0, the shared RandomState) or a method of a Generator (gen 1). */
static void random_call(PV *dst, int code, const char *fname, NpRng *r, int gen, const Args *args) {
  PV *p[6] = {0};
  switch (code) {
    case RF_SEED: {
      static const char *const names[] = {"seed"};
      bind_args(fname, args, names, 1, 0, p);
      if (!p[0] || p[0]->tag == PV_NONE) {
        rng_seed_entropy(&legacy_rng, RNG_MT19937);
      } else {
        if (p[0]->tag == PV_FLOAT) pyrt_raise("TypeError", "Cannot cast scalar from dtype('float64') to dtype('int64') according to the rule 'safe'");
        if (p[0]->tag != PV_INT && p[0]->tag != PV_BOOL && !(p[0]->tag == PV_NPSCALAR && p[0]->b == NPD_INT)) {
          not_lowered("a seed other than an int");
        }
        int64_t s = pyrt_index(p[0]);
        if (s < 0 || s > 0xffffffffLL) pyrt_raise("ValueError", "Seed must be between 0 and 2**32 - 1");
        rng_seed_legacy(&legacy_rng, (uint32_t)s);
      }
      legacy_ready = 1;
      set_none(dst);
      return;
    }
    case RF_RAND:
    case RF_RANDN: {   /* rand(d0, d1, ...), randn(d0, d1, ...) */
      no_kwargs(fname, args);
      PV size;
      if (args->npos == 0) {
        set_none(&size);
      } else {
        PyTuple *t = new_tuple(args->npos);
        for (long i = 0; i < args->npos; ++i) t->items[i] = args->pos[i];
        set_tuple(&size, t);
      }
      draw_doubles(dst, r, gen, code == RF_RAND ? D_UNIFORM01 : D_GAUSS, 0, 0, &size);
      return;
    }
    case RF_RANDOM: {
      static const char *const names[] = {"size", "dtype", "out"};
      bind_args(fname, args, names, gen ? 3 : 1, 0, p);
      if (gen && p[1] && parse_dtype(p[1]) != NPD_FLOAT) not_lowered("random() with a dtype other than float64");
      draw_doubles(dst, r, gen, D_UNIFORM01, 0, 0, p[0]);
      return;
    }
    case RF_STD_NORMAL: {
      static const char *const names[] = {"size", "dtype", "out"};
      bind_args(fname, args, names, gen ? 3 : 1, 0, p);
      draw_doubles(dst, r, gen, D_GAUSS, 0, 0, p[0]);
      return;
    }
    case RF_UNIFORM:
    case RF_NORMAL: {
      static const char *const un[] = {"low", "high", "size"};
      static const char *const nn[] = {"loc", "scale", "size"};
      bind_args(fname, args, code == RF_UNIFORM ? un : nn, 3, 0, p);
      double a0 = p[0] ? scalar_param(p[0], "an array parameter of a distribution") : 0.0;
      double a1 = p[1] ? scalar_param(p[1], "an array parameter of a distribution") : 1.0;
      if (code == RF_NORMAL) {
        if (a1 < 0) pyrt_raise("ValueError", "scale < 0");
        draw_doubles(dst, r, gen, D_NORMAL, a0, a1, p[2]);
      } else {
        double range = a1 - a0;
        if (!isfinite(range)) pyrt_raise("OverflowError", "Range exceeds valid bounds");
        draw_doubles(dst, r, gen, D_UNIFORM, a0, range, p[2]);
      }
      return;
    }
    case RF_RANDINT:
    case RF_INTEGERS: {
      static const char *const names[] = {"low", "high", "size", "dtype", "endpoint"};
      bind_args(fname, args, names, code == RF_INTEGERS ? 5 : 4, 1, p);
      if (p[3] && p[3]->tag != PV_NONE && parse_dtype(p[3]) != NPD_INT) not_lowered("a dtype other than int64 for random integers");
      draw_ints(dst, r, gen, p[0], p[1], p[2], code == RF_INTEGERS && p[4] && pyrt_truth(p[4]));
      return;
    }
    case RF_CHOICE: choice(dst, r, gen, args); return;
    case RF_SHUFFLE: {
      static const char *const names[] = {"x", "axis"};
      bind_args(fname, args, names, gen ? 2 : 1, 1, p);
      if (p[1] && pyrt_index(p[1]) != 0) not_lowered("shuffle with an axis other than 0");
      shuffle_value(r, p[0]);
      set_none(dst);
      return;
    }
    case RF_PERMUTATION: {
      static const char *const names[] = {"x", "axis"};
      bind_args(fname, args, names, gen ? 2 : 1, 1, p);
      if (p[1] && pyrt_index(p[1]) != 0) not_lowered("permutation with an axis other than 0");
      permutation(dst, r, p[0]);
      return;
    }
    case RF_DEFAULT_RNG: {
      static const char *const names[] = {"seed"};
      bind_args(fname, args, names, 1, 0, p);
      NpRng *g = pyrt_alloc(sizeof(NpRng));
      seed_generator(g, p[0]);
      dst->tag = PV_RNG;
      dst->a = (int64_t)(intptr_t)g;
      dst->b = dst->c = 0;
      return;
    }
    default: pyrt_raise("SystemError", "unknown numpy.random function");
  }
}

static const struct {
  const char *name;
  int code;
} random_funcs[] = {{"seed", RF_SEED},
                    {"rand", RF_RAND},
                    {"randn", RF_RANDN},
                    {"random", RF_RANDOM},
                    {"random_sample", RF_RANDOM},
                    {"sample", RF_RANDOM},
                    {"ranf", RF_RANDOM},
                    {"randint", RF_RANDINT},
                    {"uniform", RF_UNIFORM},
                    {"normal", RF_NORMAL},
                    {"standard_normal", RF_STD_NORMAL},
                    {"choice", RF_CHOICE},
                    {"shuffle", RF_SHUFFLE},
                    {"permutation", RF_PERMUTATION},
                    {"default_rng", RF_DEFAULT_RNG}},
  generator_methods[] = {{"random", RF_RANDOM},           {"integers", RF_INTEGERS}, {"uniform", RF_UNIFORM},
                         {"normal", RF_NORMAL},           {"standard_normal", RF_STD_NORMAL},
                         {"choice", RF_CHOICE},           {"shuffle", RF_SHUFFLE},   {"permutation", RF_PERMUTATION}};

static int random_func_index(const char *name) {
  for (size_t k = 0; k < sizeof random_funcs / sizeof random_funcs[0]; ++k) {
    if (!strcmp(random_funcs[k].name, name)) return (int)k;
  }
  return -1;
}

static int generator_method_index(const char *name) {
  for (size_t k = 0; k < sizeof generator_methods / sizeof generator_methods[0]; ++k) {
    if (!strcmp(generator_methods[k].name, name)) return (int)k;
  }
  return -1;
}

/* np.random.NAME as a value: a PV_NPFUNC numbered after the numpy functions. */
static int random_module_attr(PV *dst, const char *name) {
  int k = random_func_index(name);
  if (k < 0) return 0;
  dst->tag = PV_NPFUNC;
  dst->a = NFUNCS + k;
  dst->b = dst->c = 0;
  return 1;
}

static void call_random_func(PV *dst, int64_t k, const Args *args) {
  random_call(dst, random_funcs[k].code, random_funcs[k].name, legacy(), 0, args);
}

static int rng_has_method(const char *name) { return generator_method_index(name) >= 0; }

static void rng_call_method(PV *dst, const char *name, const PV *self, const Args *args) {
  int k = generator_method_index(name);
  if (k < 0) pyrt_raise("AttributeError", "'numpy.random._generator.Generator' object has no attribute '%s'", name);
  random_call(dst, generator_methods[k].code, name, ptr_of(self), 1, args);
}

static const char *random_func_name(int64_t k) { return random_funcs[k].name; }
