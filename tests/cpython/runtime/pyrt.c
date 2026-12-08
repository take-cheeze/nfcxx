/* The CPython 3.13 Path B runtime helpers (tests/cpython/runtime/pyrt.h). Python's semantics for the values the lowering
 * handles: ints (64-bit here; a result beyond that stops the program, see overflow), bools (ints with the values 0 and 1),
 * None, floats, strs, lists, tuples and slices, a few builtins, and the calls, attributes and subscripts that reach numpy's
 * values (pynp.c). The messages are those CPython 3.13 prints for the same errors. */
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pyrt.h"
#include "pyrt_int.h"

void pyrt_raise(const char *kind, const char *fmt, ...) {
  fflush(stdout);
  fprintf(stderr, "%s: ", kind);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  exit(1);
}

void *pyrt_alloc(size_t n) {
  void *p = calloc(1, n ? n : 1);
  if (!p) pyrt_raise("MemoryError", "out of memory");
  return p;
}

/* A result that CPython would make a bignum. The runtime keeps ints in 64 bits; this stops the program. */
static _Noreturn void overflow(void) {
  pyrt_raise("RuntimeError", "integer result beyond 64 bits (bignums are not lowered yet)");
}

/* ---- the string builder ---- */

void sb_putn(Sb *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->n + n + 1) cap *= 2;
    char *p = realloc(b->p, cap);
    if (!p) pyrt_raise("MemoryError", "out of memory");
    b->p = p;
    b->cap = cap;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}

void sb_putc(Sb *b, char c) { sb_putn(b, &c, 1); }
void sb_puts(Sb *b, const char *s) { sb_putn(b, s, strlen(s)); }

void sb_printf(Sb *b, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n < sizeof buf) {
    sb_putn(b, buf, (size_t)n);
    return;
  }
  char *big = pyrt_alloc((size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  sb_putn(b, big, (size_t)n);
  free(big);
}

/* ---- values ---- */

static int is_intlike(const PV *v) { return v->tag == PV_INT || v->tag == PV_BOOL; }
static int is_number(const PV *v) { return is_intlike(v) || v->tag == PV_FLOAT; }

static const char *const builtin_names[] = {"print", "len", "abs", "float", "int", "bool", "str", "min", "max",
                                            "sum", "round", "list", "tuple", "enumerate", "zip"};
enum { NBUILTINS = sizeof builtin_names / sizeof builtin_names[0] };

const char *pyrt_type_name(const PV *v) {
  switch (v->tag) {
    case PV_INT: return "int";
    case PV_BOOL: return "bool";
    case PV_NONE: return "NoneType";
    case PV_FUNC: return "function";
    case PV_ITER: return "range_iterator";
    case PV_FLOAT: return "float";
    case PV_STR: return "str";
    case PV_LIST: return "list";
    case PV_TUPLE: return "tuple";
    case PV_SLICE: return "slice";
    case PV_MODULE: return "module";
    case PV_BUILTIN: return "builtin_function_or_method";
    case PV_NPFUNC: return "function";
    case PV_BOUND: return "builtin_function_or_method";
    case PV_NDARRAY: return "numpy.ndarray";
    case PV_DTYPE: return v->b ? "numpy.dtype" : "type";
    case PV_ELLIPSIS: return "ellipsis";
    case PV_SEQITER: return "iterator";
    case PV_DICT: return "dict";
    case PV_RNG: return "numpy.random._generator.Generator";
    case PV_DICTVIEW: {
      static const char *const n[] = {"dict_keys", "dict_values", "dict_items"};
      return n[v->b];
    }
    case PV_NPSCALAR: {
      static const char *const n[] = {"numpy.bool", "numpy.int64", "numpy.float64"};
      return (v->b >= 0 && v->b < 3) ? n[v->b] : "numpy.generic";
    }
    default: return "unbound";
  }
}

void set_int(PV *dst, int64_t x) {
  dst->tag = PV_INT;
  dst->a = x;
  dst->b = 0;
  dst->c = 0;
}

void set_bool(PV *dst, int x) {
  dst->tag = PV_BOOL;
  dst->a = x ? 1 : 0;
  dst->b = 0;
  dst->c = 0;
}

void set_none(PV *dst) {
  dst->tag = PV_NONE;
  dst->a = dst->b = dst->c = 0;
}

void set_float(PV *dst, double x) {
  int64_t bits;
  memcpy(&bits, &x, sizeof bits);
  dst->tag = PV_FLOAT;
  dst->a = bits;
  dst->b = 0;
  dst->c = 0;
}

double pv_float(const PV *v) {
  double x;
  memcpy(&x, &v->a, sizeof x);
  return x;
}

static void set_ptr(PV *dst, int64_t tag, const void *p) {
  dst->tag = tag;
  dst->a = (int64_t)(intptr_t)p;
  dst->b = 0;
  dst->c = 0;
}

static void *ptr_of(const PV *v) { return (void *)(intptr_t)v->a; }

void set_str(PV *dst, const char *s, size_t n) {
  PyStr *p = pyrt_alloc(sizeof(PyStr) + n + 1);
  p->len = (int64_t)n;
  memcpy(p->s, s, n);
  p->s[n] = 0;
  set_ptr(dst, PV_STR, p);
}

int str_eq(const PV *v, const char *s) {
  if (v->tag != PV_STR) return 0;
  const PyStr *p = ptr_of(v);
  return (size_t)p->len == strlen(s) && memcmp(p->s, s, (size_t)p->len) == 0;
}

PyTuple *new_tuple(int64_t n) {
  PyTuple *t = pyrt_alloc(sizeof(PyTuple) + (size_t)n * sizeof(PV));
  t->len = n;
  return t;
}

void set_tuple(PV *dst, PyTuple *t) { set_ptr(dst, PV_TUPLE, t); }

PyList *new_list(int64_t n) {
  PyList *l = pyrt_alloc(sizeof(PyList));
  l->len = n;
  l->cap = n > 4 ? n : 4;
  l->items = pyrt_alloc((size_t)l->cap * sizeof(PV));
  return l;
}

void list_append(PyList *l, const PV *v) {
  if (l->len == l->cap) {
    l->cap *= 2;
    PV *items = realloc(l->items, (size_t)l->cap * sizeof(PV));
    if (!items) pyrt_raise("MemoryError", "out of memory");
    l->items = items;
  }
  l->items[l->len++] = *v;
}

void set_list(PV *dst, PyList *l) { set_ptr(dst, PV_LIST, l); }

int pyrt_is_seq(const PV *v) { return v->tag == PV_LIST || v->tag == PV_TUPLE; }

int64_t pyrt_index(const PV *v) {
  if (is_intlike(v)) return v->a;
  if (v->tag == PV_NPSCALAR && v->b != 2) return v->a;   /* numpy bool and int64 scalars */
  pyrt_raise("TypeError", "'%s' object cannot be interpreted as an integer", pyrt_type_name(v));
}

/* ---- floats: Python's repr ---- */

int pyrt_shortest(double x, char *digits, int *decpt) {
  char buf[40];
  for (int p = 1; p <= 17; ++p) {
    snprintf(buf, sizeof buf, "%.*e", p - 1, x);
    if (p == 17 || strtod(buf, NULL) == x) break;
  }
  /* buf is d[.ddd]e[+-]XX */
  int n = 0;
  char *e = strchr(buf, 'e');
  for (char *c = buf; c < e; ++c) {
    if (*c >= '0' && *c <= '9') digits[n++] = *c;
  }
  while (n > 1 && digits[n - 1] == '0') --n;
  digits[n] = 0;
  *decpt = atoi(e + 1) + 1;
  return n;
}

void pyrt_float_repr(Sb *b, double x) {
  if (isnan(x)) {
    sb_puts(b, "nan");
    return;
  }
  if (isinf(x)) {
    sb_puts(b, x < 0 ? "-inf" : "inf");
    return;
  }
  if (signbit(x)) sb_putc(b, '-');
  x = fabs(x);
  if (x == 0) {
    sb_puts(b, "0.0");
    return;
  }
  char d[24];
  int decpt;
  int n = pyrt_shortest(x, d, &decpt);
  if (decpt > -4 && decpt <= 16) {
    if (decpt <= 0) {
      sb_puts(b, "0.");
      for (int i = 0; i < -decpt; ++i) sb_putc(b, '0');
      sb_putn(b, d, (size_t)n);
    } else if (decpt >= n) {
      sb_putn(b, d, (size_t)n);
      for (int i = n; i < decpt; ++i) sb_putc(b, '0');
      sb_puts(b, ".0");
    } else {
      sb_putn(b, d, (size_t)decpt);
      sb_putc(b, '.');
      sb_putn(b, d + decpt, (size_t)(n - decpt));
    }
  } else {
    sb_putc(b, d[0]);
    if (n > 1) {
      sb_putc(b, '.');
      sb_putn(b, d + 1, (size_t)(n - 1));
    }
    int e = decpt - 1;
    sb_printf(b, "e%c%02d", e < 0 ? '-' : '+', e < 0 ? -e : e);
  }
}

/* ---- str and repr ---- */

static void str_repr(Sb *b, const PyStr *s) {
  int has_sq = memchr(s->s, '\'', (size_t)s->len) != NULL, has_dq = memchr(s->s, '"', (size_t)s->len) != NULL;
  char q = (has_sq && !has_dq) ? '"' : '\'';
  sb_putc(b, q);
  for (int64_t i = 0; i < s->len; ++i) {
    unsigned char c = (unsigned char)s->s[i];
    if (c == (unsigned char)q || c == '\\') {
      sb_putc(b, '\\');
      sb_putc(b, (char)c);
    } else if (c == '\n') {
      sb_puts(b, "\\n");
    } else if (c == '\r') {
      sb_puts(b, "\\r");
    } else if (c == '\t') {
      sb_puts(b, "\\t");
    } else if (c < 0x20 || c == 0x7f) {
      sb_printf(b, "\\x%02x", c);
    } else {
      sb_putc(b, (char)c);
    }
  }
  sb_putc(b, q);
}

static void seq_repr(Sb *b, const PV *items, int64_t n, int tuple) {
  sb_putc(b, tuple ? '(' : '[');
  for (int64_t i = 0; i < n; ++i) {
    if (i) sb_puts(b, ", ");
    pyrt_repr_of(b, &items[i]);
  }
  if (tuple && n == 1) sb_putc(b, ',');
  sb_putc(b, tuple ? ')' : ']');
}

static const char *module_name(int64_t m) {
  return m == PYMOD_NUMPY ? "numpy" : m == PYMOD_LINALG ? "numpy.linalg" : "numpy.random";
}

void pyrt_repr_of(Sb *b, const PV *v) {
  switch (v->tag) {
    case PV_INT: sb_printf(b, "%lld", (long long)v->a); return;
    case PV_BOOL: sb_puts(b, v->a ? "True" : "False"); return;
    case PV_NONE: sb_puts(b, "None"); return;
    case PV_FLOAT: pyrt_float_repr(b, pv_float(v)); return;
    case PV_STR: str_repr(b, ptr_of(v)); return;
    case PV_LIST: {
      const PyList *l = ptr_of(v);
      seq_repr(b, l->items, l->len, 0);
      return;
    }
    case PV_TUPLE: {
      const PyTuple *t = ptr_of(v);
      seq_repr(b, t->items, t->len, 1);
      return;
    }
    case PV_SLICE: {
      const PySlice *s = ptr_of(v);
      sb_puts(b, "slice(");
      pyrt_repr_of(b, &s->start);
      sb_puts(b, ", ");
      pyrt_repr_of(b, &s->stop);
      sb_puts(b, ", ");
      pyrt_repr_of(b, &s->step);
      sb_putc(b, ')');
      return;
    }
    case PV_ITER:
      if (v->c == 1) sb_printf(b, "range(%lld, %lld)", (long long)v->a, (long long)v->b);
      else sb_printf(b, "range(%lld, %lld, %lld)", (long long)v->a, (long long)v->b, (long long)v->c);
      return;
    case PV_ELLIPSIS: sb_puts(b, "Ellipsis"); return;
    case PV_FUNC: sb_puts(b, "<function>"); return;
    case PV_BUILTIN:
      sb_printf(b, "<built-in function %s>", v->a < NBUILTINS ? builtin_names[v->a] : obj_builtin_name((int)(v->a - NBUILTINS)));
      return;
    case PV_DICT:
    case PV_DICTVIEW: obj_repr(b, v); return;
    case PV_MODULE: sb_printf(b, "<module '%s'>", module_name(v->a)); return;
    case PV_RNG: sb_puts(b, "Generator(PCG64)"); return;
    case PV_BOUND: sb_puts(b, "<bound method>"); return;
    case PV_SEQITER: sb_puts(b, "<iterator>"); return;
    case PV_NDARRAY:
    case PV_NPSCALAR:
    case PV_DTYPE:
    case PV_NPFUNC: np_repr(b, v); return;
    default: sb_puts(b, "<unbound>"); return;
  }
}

void pyrt_str_of(Sb *b, const PV *v) {
  switch (v->tag) {
    case PV_STR: {
      const PyStr *s = ptr_of(v);
      sb_putn(b, s->s, (size_t)s->len);
      return;
    }
    case PV_NDARRAY:
    case PV_NPSCALAR:
    case PV_DTYPE:
    case PV_NPFUNC: np_str(b, v); return;
    default: pyrt_repr_of(b, v); return;
  }
}

void pyrt_print_result(PV *v) {
  if (v->tag == PV_UNBOUND) {
    fflush(stdout);
    fprintf(stderr, "AttributeError: module has no attribute 'result'\n");
    exit(1);
  }
  Sb b = {0};
  pyrt_str_of(&b, v);
  sb_putc(&b, '\n');
  fwrite(b.p, 1, b.n, stdout);
  free(b.p);
}

/* ---- truth and equality ---- */

static int truth(const PV *v) {
  switch (v->tag) {
    case PV_INT:
    case PV_BOOL: return v->a != 0;
    case PV_NONE: return 0;
    case PV_FLOAT: return pv_float(v) != 0;
    case PV_STR: return ((const PyStr *)ptr_of(v))->len != 0;
    case PV_LIST: return ((const PyList *)ptr_of(v))->len != 0;
    case PV_TUPLE: return ((const PyTuple *)ptr_of(v))->len != 0;
    case PV_DICT:
    case PV_DICTVIEW: return obj_len(v) != 0;
    case PV_NDARRAY:
    case PV_NPSCALAR: return np_truth(v);
    default: return 1;   /* functions, iterators, modules ... are true */
  }
}

int pyrt_truth(PV *a) { return truth(a); }

static double num_float(const PV *v) { return v->tag == PV_FLOAT ? pv_float(v) : (double)v->a; }

int pyrt_equal(const PV *a, const PV *b) {
  if (is_number(a) && is_number(b)) {
    if (is_intlike(a) && is_intlike(b)) return a->a == b->a;
    return num_float(a) == num_float(b);
  }
  if (np_is_np(a) || np_is_np(b)) {
    PV r;
    np_cmp(2, &r, (PV *)a, (PV *)b);
    return truth(&r);
  }
  int eq;
  if (np_equal_dtype(a, b, &eq)) return eq;
  if (a->tag != b->tag) return 0;
  switch (a->tag) {
    case PV_NONE:
    case PV_ELLIPSIS: return 1;
    case PV_DICT: return obj_equal(a, b);
    case PV_DICTVIEW: return a->b == b->b && obj_equal(a, b);
    case PV_STR: {
      const PyStr *x = ptr_of(a), *y = ptr_of(b);
      return x->len == y->len && memcmp(x->s, y->s, (size_t)x->len) == 0;
    }
    case PV_LIST:
    case PV_TUPLE: {
      int64_t n = pyrt_seq_len(a);
      if (n != pyrt_seq_len(b)) return 0;
      for (int64_t i = 0; i < n; ++i) {
        PV x, y;
        pyrt_seq_item(a, i, &x);
        pyrt_seq_item(b, i, &y);
        if (!pyrt_equal(&x, &y)) return 0;
      }
      return 1;
    }
    default: return a->a == b->a && a->b == b->b;
  }
}

/* ---- arithmetic ---- */

static const char *const nb_sym[] = {"+", "&", "//", "<<", "@", "*", "%", "|", "**", ">>", "-", "/", "^"};

static int binop_inplace;   /* the operator being reported is an in-place one (+=, ...) */

static _Noreturn void unsupported(int op, const PV *a, const PV *b) {
  pyrt_raise("TypeError", "unsupported operand type(s) for %s%s: '%s' and '%s'", nb_sym[op],
             binop_inplace ? "=" : op == 8 ? " or pow()" : "", pyrt_type_name(a), pyrt_type_name(b));
}

static int64_t int_pow(int64_t x, int64_t y) {
  int64_t r = 1;
  while (y > 0) {
    if (y & 1) {
      if (__builtin_mul_overflow(r, x, &r)) overflow();
    }
    y >>= 1;
    if (y && __builtin_mul_overflow(x, x, &x)) overflow();
  }
  return r;
}

/* Python's float divmod (Objects/floatobject.c float_divmod), which numpy's npy_divmod also follows. b is not 0. */
void pyrt_float_divmod(double vx, double wx, double *floordiv, double *mod) {
  double m = fmod(vx, wx);
  double div = (vx - m) / wx;
  if (m) {
    if ((wx < 0) != (m < 0)) {
      m += wx;
      div -= 1.0;
    }
  } else {
    m = copysign(0.0, wx);
  }
  double fd;
  if (div) {
    fd = floor(div);
    if (div - fd > 0.5) fd += 1.0;
  } else {
    fd = copysign(0.0, vx / wx);
  }
  *floordiv = fd;
  *mod = m;
}

static void int_binop(int op, PV *dst, int64_t x, int64_t y, const PV *a, const PV *b) {
  int64_t r = 0;
  switch (op) {
    case 0:
      if (__builtin_add_overflow(x, y, &r)) overflow();
      break;
    case 10:
      if (__builtin_sub_overflow(x, y, &r)) overflow();
      break;
    case 5:
      if (__builtin_mul_overflow(x, y, &r)) overflow();
      break;
    case 2:   /* floor division: the quotient rounds toward minus infinity */
      if (y == 0) pyrt_raise("ZeroDivisionError", "integer division or modulo by zero");
      if (y == -1) {
        if (__builtin_sub_overflow((int64_t)0, x, &r)) overflow();
        break;
      }
      r = x / y;
      if (x % y != 0 && ((x < 0) != (y < 0))) r -= 1;
      break;
    case 6:   /* modulo: the result takes the sign of the divisor */
      if (y == 0) pyrt_raise("ZeroDivisionError", "integer modulo by zero");
      if (y == -1) {
        r = 0;
        break;
      }
      r = x % y;
      if (r != 0 && ((r < 0) != (y < 0))) r += y;
      break;
    case 11:
      if (y == 0) pyrt_raise("ZeroDivisionError", "division by zero");
      set_float(dst, (double)x / (double)y);
      return;
    case 8:
      if (y < 0) {
        if (x == 0) pyrt_raise("ZeroDivisionError", "0.0 cannot be raised to a negative power");
        set_float(dst, pow((double)x, (double)y));
        return;
      }
      r = int_pow(x, y);
      break;
    case 1:
    case 7:
    case 12:
      r = op == 1 ? (x & y) : op == 7 ? (x | y) : (x ^ y);
      if (a->tag == PV_BOOL && b->tag == PV_BOOL) {
        set_bool(dst, (int)r);
        return;
      }
      break;
    case 3:
      if (y < 0) pyrt_raise("ValueError", "negative shift count");
      if (x == 0) break;
      if (y >= 63 || (x > 0 ? x > (INT64_MAX >> y) : x < (INT64_MIN >> y))) overflow();
      r = (int64_t)((uint64_t)x << y);
      break;
    case 9:
      if (y < 0) pyrt_raise("ValueError", "negative shift count");
      r = y >= 63 ? (x < 0 ? -1 : 0) : (x >> y);
      break;
    default: unsupported(op, a, b);
  }
  set_int(dst, r);
}

static void float_binop(int op, PV *dst, double x, double y, const PV *a, const PV *b) {
  double r;
  switch (op) {
    case 0: r = x + y; break;
    case 10: r = x - y; break;
    case 5: r = x * y; break;
    case 11:
      if (y == 0) pyrt_raise("ZeroDivisionError", "float division by zero");
      r = x / y;
      break;
    case 2:
    case 6: {
      if (y == 0) pyrt_raise("ZeroDivisionError", op == 2 ? "float floor division by zero" : "float modulo by zero");
      double fd, m;
      pyrt_float_divmod(x, y, &fd, &m);
      r = op == 2 ? fd : m;
      break;
    }
    case 8:
      if (x == 0 && y < 0) pyrt_raise("ZeroDivisionError", "zero to a negative power");
      if (x < 0 && y != floor(y) && isfinite(y)) {
        pyrt_raise("RuntimeError", "a negative float to a fractional power is a complex (complex is not lowered yet)");
      }
      r = pow(x, y);
      break;
    default: unsupported(op, a, b);
  }
  set_float(dst, r);
}

static void seq_concat(PV *dst, const PV *a, const PV *b) {
  int64_t na = pyrt_seq_len(a), nb = pyrt_seq_len(b);
  if (a->tag == PV_LIST) {
    PyList *l = new_list(0);
    for (int64_t i = 0; i < na + nb; ++i) {
      PV x;
      pyrt_seq_item(i < na ? a : b, i < na ? i : i - na, &x);
      list_append(l, &x);
    }
    set_list(dst, l);
  } else {
    PyTuple *t = new_tuple(na + nb);
    for (int64_t i = 0; i < na + nb; ++i) pyrt_seq_item(i < na ? a : b, i < na ? i : i - na, &t->items[i]);
    set_tuple(dst, t);
  }
}

/* s * n, xs * n: a new str, list or tuple (n <= 0 makes an empty one) */
static void seq_repeat(PV *dst, const PV *a, int64_t n) {
  if (n < 0) n = 0;
  if (a->tag == PV_STR) {
    const PyStr *x = ptr_of(a);
    if (x->len && n > INT64_MAX / 4 / x->len) pyrt_raise("MemoryError", "%s", "repeated sequence too large");
    PyStr *p = pyrt_alloc(sizeof(PyStr) + (size_t)(x->len * n) + 1);
    p->len = x->len * n;
    for (int64_t i = 0; i < n; ++i) memcpy(p->s + i * x->len, x->s, (size_t)x->len);
    set_ptr(dst, PV_STR, p);
    return;
  }
  int64_t na = pyrt_seq_len(a);
  if (na && n > INT64_MAX / 64 / na) pyrt_raise("MemoryError", "%s", "repeated sequence too large");
  if (a->tag == PV_LIST) {
    PyList *l = new_list(0);
    for (int64_t i = 0; i < na * n; ++i) {
      PV x;
      pyrt_seq_item(a, i % na, &x);
      list_append(l, &x);
    }
    set_list(dst, l);
  } else {
    PyTuple *t = new_tuple(na * n);
    for (int64_t i = 0; i < na * n; ++i) pyrt_seq_item(a, i % na, &t->items[i]);
    set_tuple(dst, t);
  }
}

void pyrt_binop(long opl, PV *dst, PV *a, PV *b) {
  int op = (int)opl;
  int inplace = op >= 13;
  if (inplace) op -= 13;
  if (op < 0 || op > 12) pyrt_raise("SystemError", "pyrt_binop: unknown operator");
  binop_inplace = inplace;
  if (np_is_np(a) || np_is_np(b)) {
    np_binop(inplace ? op + 13 : op, dst, a, b);
    return;
  }
  if (is_intlike(a) && is_intlike(b)) {
    int_binop(op, dst, a->a, b->a, a, b);
    return;
  }
  if (is_number(a) && is_number(b)) {
    float_binop(op, dst, num_float(a), num_float(b), a, b);
    return;
  }
  if (op == 5 && (((pyrt_is_seq(a) || a->tag == PV_STR) && is_intlike(b)) ||
                  ((pyrt_is_seq(b) || b->tag == PV_STR) && is_intlike(a)))) {
    seq_repeat(dst, is_intlike(b) ? a : b, is_intlike(b) ? b->a : a->a);
    return;
  }
  if (op == 6 && a->tag == PV_STR) {
    obj_str_mod(dst, a, b);
    return;
  }
  if (op == 0 && a->tag == PV_STR && b->tag == PV_STR) {
    const PyStr *x = ptr_of(a), *y = ptr_of(b);
    PyStr *p = pyrt_alloc(sizeof(PyStr) + (size_t)(x->len + y->len) + 1);
    p->len = x->len + y->len;
    memcpy(p->s, x->s, (size_t)x->len);
    memcpy(p->s + x->len, y->s, (size_t)y->len);
    set_ptr(dst, PV_STR, p);
    return;
  }
  if (op == 0 && a->tag == b->tag && pyrt_is_seq(a)) {
    if (inplace && a->tag == PV_LIST) {   /* xs += ys extends the list in place */
      pyrt_list_extend(a, b);
      *dst = *a;
      return;
    }
    seq_concat(dst, a, b);
    return;
  }
  if (op == 0 && a->tag == PV_STR) {
    pyrt_raise("TypeError", "can only concatenate str (not \"%s\") to str", pyrt_type_name(b));
  }
  if (op == 0 && pyrt_is_seq(a)) {
    pyrt_raise("TypeError", "can only concatenate %s (not \"%s\") to %s", pyrt_type_name(a), pyrt_type_name(b),
               pyrt_type_name(a));
  }
  unsupported(op, a, b);
}

/* The order of two values for <, <=, >, >= (-1, 0, 1), or 2 when they are not ordered (a NaN). */
static int order(int op, const PV *a, const PV *b) {
  static const char *const sym[] = {"<", "<=", "==", "!=", ">", ">="};
  if (is_intlike(a) && is_intlike(b)) return a->a < b->a ? -1 : a->a > b->a;
  if (is_number(a) && is_number(b)) {
    double x = num_float(a), y = num_float(b);
    if (x != x || y != y) return 2;
    return x < y ? -1 : x > y;
  }
  if (a->tag == PV_STR && b->tag == PV_STR) {
    const PyStr *x = ptr_of(a), *y = ptr_of(b);
    int64_t n = x->len < y->len ? x->len : y->len;
    int c = memcmp(x->s, y->s, (size_t)n);
    if (c) return c < 0 ? -1 : 1;
    return x->len < y->len ? -1 : x->len > y->len;
  }
  if (a->tag == b->tag && pyrt_is_seq(a)) {
    int64_t na = pyrt_seq_len(a), nb = pyrt_seq_len(b);
    for (int64_t i = 0; i < na && i < nb; ++i) {
      PV x, y;
      pyrt_seq_item(a, i, &x);
      pyrt_seq_item(b, i, &y);
      if (!pyrt_equal(&x, &y)) return order(op, &x, &y);
    }
    return na < nb ? -1 : na > nb;
  }
  pyrt_raise("TypeError", "'%s' not supported between instances of '%s' and '%s'", sym[op], pyrt_type_name(a),
             pyrt_type_name(b));
}

void pyrt_cmp(long op, PV *dst, PV *a, PV *b) {
  if (np_is_np(a) || np_is_np(b)) {
    np_cmp((int)op, dst, a, b);
    return;
  }
  if (op == 2 || op == 3) {
    int eq = pyrt_equal(a, b);
    set_bool(dst, op == 2 ? eq : !eq);
    return;
  }
  int c = order((int)op, a, b);
  int r;
  if (c == 2) {
    r = 0;
  } else {
    switch (op) {
      case 0: r = c < 0; break;
      case 1: r = c <= 0; break;
      case 4: r = c > 0; break;
      default: r = c >= 0; break;
    }
  }
  set_bool(dst, r);
}

void pyrt_unop(long op, PV *dst, PV *a) {
  if (op == 1) {
    set_bool(dst, !truth(a));
    return;
  }
  if (op == 2) {
    set_bool(dst, truth(a));
    return;
  }
  if (np_is_np(a)) {
    np_unop((int)op, dst, a);
    return;
  }
  static const char *const sym[] = {"-", "", "", "~", "+"};
  if (is_intlike(a)) {
    int64_t r = a->a;
    if (op == 0 && __builtin_sub_overflow((int64_t)0, a->a, &r)) overflow();
    if (op == 3) r = ~a->a;
    set_int(dst, r);
    return;
  }
  if (a->tag == PV_FLOAT && (op == 0 || op == 4)) {
    set_float(dst, op == 0 ? -pv_float(a) : pv_float(a));
    return;
  }
  pyrt_raise("TypeError", "bad operand type for unary %s: '%s'", sym[op], pyrt_type_name(a));
}

/* ---- names and frames ---- */

void pyrt_check_name(PV *g, const char *name) {
  if (g->tag == PV_UNBOUND) pyrt_raise("NameError", "name '%s' is not defined", name);
}

void pyrt_check_local(PV *l, const char *name) {
  if (l->tag == PV_UNBOUND) {
    pyrt_raise("UnboundLocalError", "cannot access local variable '%s' where it is not associated with a value", name);
  }
}

void pyrt_init_frame(PV *loc, long n) {
  if (n > 0) memset(loc, 0, (size_t)n * sizeof(PV));
}

/* ---- iteration ---- */

void pyrt_range(PV *dst, long argc, PV *args) {
  int64_t v[3];
  for (long k = 0; k < argc; ++k) {
    if (!is_intlike(&args[k])) {
      pyrt_raise("TypeError", "'%s' object cannot be interpreted as an integer", pyrt_type_name(&args[k]));
    }
    v[k] = args[k].a;
  }
  int64_t start = 0, stop, step = 1;
  if (argc == 1) {
    stop = v[0];
  } else {
    start = v[0];
    stop = v[1];
    if (argc == 3) step = v[2];
  }
  if (step == 0) pyrt_raise("ValueError", "range() arg 3 must not be zero");
  dst->tag = PV_ITER;
  dst->a = start;
  dst->b = stop;
  dst->c = step;
}

static int64_t range_len(const PV *r) {
  int64_t start = r->a, stop = r->b, step = r->c;
  if (step > 0) return start < stop ? (int64_t)(((uint64_t)stop - (uint64_t)start - 1) / (uint64_t)step + 1) : 0;
  return start > stop ? (int64_t)(((uint64_t)start - (uint64_t)stop - 1) / (uint64_t)(-(uint64_t)step) + 1) : 0;
}

static int64_t str_chars(const PyStr *s) {
  int64_t n = 0;
  for (int64_t i = 0; i < s->len; ++i) n += ((unsigned char)s->s[i] & 0xc0) != 0x80;
  return n;
}

int64_t pyrt_seq_len(const PV *v) {
  switch (v->tag) {
    case PV_LIST: return ((const PyList *)ptr_of(v))->len;
    case PV_TUPLE: return ((const PyTuple *)ptr_of(v))->len;
    case PV_ITER: return range_len(v);
    case PV_STR: return str_chars(ptr_of(v));
    case PV_NDARRAY: return np_len(v);
    case PV_DICT:
    case PV_DICTVIEW: return obj_len(v);
    default: pyrt_raise("TypeError", "'%s' object is not iterable", pyrt_type_name(v));
  }
}

void pyrt_seq_item(const PV *v, int64_t i, PV *dst) {
  switch (v->tag) {
    case PV_LIST: *dst = ((const PyList *)ptr_of(v))->items[i]; return;
    case PV_TUPLE: *dst = ((const PyTuple *)ptr_of(v))->items[i]; return;
    case PV_ITER: set_int(dst, v->a + i * v->c); return;
    case PV_STR: {
      const PyStr *s = ptr_of(v);
      int64_t k = 0, at = 0;
      for (; at < s->len; ++at) {
        if (((unsigned char)s->s[at] & 0xc0) != 0x80 && k++ == i) break;
      }
      int64_t end = at + 1;
      while (end < s->len && ((unsigned char)s->s[end] & 0xc0) == 0x80) ++end;
      set_str(dst, s->s + at, (size_t)(end - at));
      return;
    }
    case PV_NDARRAY: np_item(v, i, dst); return;
    case PV_DICT:
    case PV_DICTVIEW: obj_item(v, i, dst); return;
    default: pyrt_raise("TypeError", "'%s' object is not iterable", pyrt_type_name(v));
  }
}

void pyrt_get_iter(PV *dst, PV *src) {
  if (src->tag == PV_SEQITER) {
    *dst = *src;
    return;
  }
  if (src->tag == PV_NDARRAY && np_len(src) < 0) pyrt_raise("TypeError", "iteration over a 0-d array");
  pyrt_seq_len(src);   /* raises for a value that is not iterable */
  PySeqIter *it = pyrt_alloc(sizeof(PySeqIter));
  it->seq = *src;
  it->next = 0;
  set_ptr(dst, PV_SEQITER, it);
}

/* Yields the next value of an iterator into dst, or returns 0 when it is exhausted. */
int pyrt_for_iter(PV *it, PV *dst) {
  if (it->tag == PV_SEQITER) {
    PySeqIter *s = ptr_of(it);
    if (s->next >= pyrt_seq_len(&s->seq)) return 0;
    pyrt_seq_item(&s->seq, s->next++, dst);
    return 1;
  }
  if (it->tag != PV_ITER) pyrt_raise("SystemError", "pyrt_for_iter: not an iterator");
  int64_t cur = it->a, stop = it->b, step = it->c;
  int more = step > 0 ? cur < stop : cur > stop;
  if (!more) return 0;
  set_int(dst, cur);
  int64_t next;
  /* a step past the 64-bit range is past the stop too, since the stop is a 64-bit value */
  it->a = __builtin_add_overflow(cur, step, &next) ? stop : next;
  return 1;
}

void pyrt_unpack(PV *base, long n) {
  PV seq = base[0];
  if (seq.tag == PV_SEQITER) pyrt_raise("RuntimeError", "unpacking an iterator is not lowered yet");
  if (!pyrt_is_seq(&seq) && seq.tag != PV_NDARRAY && seq.tag != PV_ITER && seq.tag != PV_STR) {
    pyrt_raise("TypeError", "cannot unpack non-iterable %s object", pyrt_type_name(&seq));
  }
  int64_t len = pyrt_seq_len(&seq);
  if (len < n) pyrt_raise("ValueError", "not enough values to unpack (expected %ld, got %lld)", n, (long long)len);
  if (len > n) pyrt_raise("ValueError", "too many values to unpack (expected %ld)", n);
  for (long i = 0; i < n; ++i) pyrt_seq_item(&seq, i, &base[n - 1 - i]);
}

/* ---- constants ---- */

/* The lowering encodes a constant as text: N None, T True, F False, E Ellipsis, i<decimal>; an int, f<16 hex digits> the
 * bits of a float, s<length>:<bytes> a str, t<count>: and the items a tuple. */
static const char *decode_const(const char *p, PV *dst) {
  switch (*p++) {
    case 'N': set_none(dst); return p;
    case 'T': set_bool(dst, 1); return p;
    case 'F': set_bool(dst, 0); return p;
    case 'E':
      dst->tag = PV_ELLIPSIS;
      dst->a = dst->b = dst->c = 0;
      return p;
    case 'i': {
      char *end;
      set_int(dst, strtoll(p, &end, 10));
      return end + 1;
    }
    case 'f': {
      uint64_t bits = 0;
      for (int k = 0; k < 16; ++k) {
        char c = *p++;
        bits = bits << 4 | (uint64_t)(c <= '9' ? c - '0' : c - 'a' + 10);
      }
      double x;
      memcpy(&x, &bits, sizeof x);
      set_float(dst, x);
      return p;
    }
    case 's': {
      char *end;
      long n = strtol(p, &end, 10);
      set_str(dst, end + 1, (size_t)n);
      return end + 1 + n;
    }
    case 't': {
      char *end;
      long n = strtol(p, &end, 10);
      p = end + 1;
      PyTuple *t = new_tuple(n);
      for (long i = 0; i < n; ++i) p = decode_const(p, &t->items[i]);
      set_tuple(dst, t);
      return p;
    }
    default: pyrt_raise("SystemError", "pyrt_const: bad encoding");
  }
}

/* Each constant site's data is decoded once: the values are immutable, so the same object is reused. */
typedef struct ConstEntry {
  const char *key;
  PV v;
} ConstEntry;
static ConstEntry *const_cache;
static size_t const_cap, const_used;

static void const_put(ConstEntry *tab, size_t cap, const ConstEntry *e) {
  size_t h = ((uintptr_t)e->key >> 3) & (cap - 1);
  while (tab[h].key) h = (h + 1) & (cap - 1);
  tab[h] = *e;
}

void pyrt_const(PV *dst, const char *enc) {
  if (const_used * 2 >= const_cap) {
    size_t cap = const_cap ? const_cap * 2 : 64;
    ConstEntry *tab = pyrt_alloc(cap * sizeof *tab);
    for (size_t i = 0; i < const_cap; ++i) {
      if (const_cache[i].key) const_put(tab, cap, &const_cache[i]);
    }
    free(const_cache);
    const_cache = tab;
    const_cap = cap;
  }
  size_t h = ((uintptr_t)enc >> 3) & (const_cap - 1);
  while (const_cache[h].key) {
    if (const_cache[h].key == enc) {
      *dst = const_cache[h].v;
      return;
    }
    h = (h + 1) & (const_cap - 1);
  }
  decode_const(enc, dst);
  const_cache[h].key = enc;
  const_cache[h].v = *dst;
  ++const_used;
}

/* ---- containers ---- */

void pyrt_build_list(PV *dst, PV *items, long n) {
  PyList *l = new_list(n);
  for (long i = 0; i < n; ++i) l->items[i] = items[i];
  set_list(dst, l);
}

void pyrt_build_tuple(PV *dst, PV *items, long n) {
  PyTuple *t = new_tuple(n);
  for (long i = 0; i < n; ++i) t->items[i] = items[i];
  set_tuple(dst, t);
}

void pyrt_list_extend(PV *list, PV *seq) {
  if (list->tag != PV_LIST) pyrt_raise("SystemError", "pyrt_list_extend: not a list");
  PyList *l = ptr_of(list);
  PV s = *seq;
  int64_t n = pyrt_seq_len(&s);
  for (int64_t i = 0; i < n; ++i) {
    PV x;
    pyrt_seq_item(&s, i, &x);
    list_append(l, &x);
  }
}

void pyrt_build_slice(PV *dst, PV *items, long n) {
  PySlice *s = pyrt_alloc(sizeof(PySlice));
  s->start = items[0];
  s->stop = items[1];
  if (n == 3) s->step = items[2];
  else set_none(&s->step);
  set_ptr(dst, PV_SLICE, s);
}

/* The indices of a slice over a sequence of length len (PySlice_Unpack and PySlice_AdjustIndices): start, step, count. */
void pyrt_slice_indices(const PV *slice, int64_t len, int64_t *start, int64_t *step, int64_t *count) {
  const PySlice *s = ptr_of(slice);
  int64_t st = 1;
  if (s->step.tag != PV_NONE) {
    if (s->step.tag != PV_INT && s->step.tag != PV_BOOL && s->step.tag != PV_NPSCALAR) {
      pyrt_raise("TypeError", "slice indices must be integers or None or have an __index__ method");
    }
    st = pyrt_index(&s->step);
    if (st == 0) pyrt_raise("ValueError", "slice step cannot be zero");
  }
  int64_t lo, hi;
  const PV *bounds[2] = {&s->start, &s->stop};
  int64_t *outs[2] = {&lo, &hi};
  for (int k = 0; k < 2; ++k) {
    const PV *b = bounds[k];
    if (b->tag == PV_NONE) {
      *outs[k] = st < 0 ? (k == 0 ? len - 1 : -1) : (k == 0 ? 0 : len);
      continue;
    }
    if (b->tag != PV_INT && b->tag != PV_BOOL && b->tag != PV_NPSCALAR) {
      pyrt_raise("TypeError", "slice indices must be integers or None or have an __index__ method");
    }
    int64_t x = pyrt_index(b);
    if (x < 0) {
      x += len;
      if (x < 0) x = st < 0 ? -1 : 0;
    } else if (x >= len) {
      x = st < 0 ? len - 1 : len;
    }
    *outs[k] = x;
  }
  int64_t n = 0;
  if (st < 0) {
    if (hi < lo) n = (lo - hi - 1) / (-st) + 1;
  } else if (lo < hi) {
    n = (hi - lo - 1) / st + 1;
  }
  *start = lo;
  *step = st;
  *count = n;
}

static int64_t seq_index(const PV *obj, const PV *key, int64_t len) {
  if (!is_intlike(key) && !(key->tag == PV_NPSCALAR && key->b != 2)) {
    pyrt_raise("TypeError", "%s indices must be integers or slices, not %s", pyrt_type_name(obj),
               pyrt_type_name(key));
  }
  int64_t i = pyrt_index(key);
  if (i < 0) i += len;
  if (i < 0 || i >= len) {
    pyrt_raise("IndexError", "%s index out of range", pyrt_type_name(obj));
  }
  return i;
}

void pyrt_getitem(PV *dst, PV *obj, PV *key) {
  PV o = *obj, k = *key;
  if (o.tag == PV_NDARRAY || o.tag == PV_NPSCALAR) {
    np_getitem(dst, &o, &k);
    return;
  }
  if (o.tag == PV_LIST || o.tag == PV_TUPLE || o.tag == PV_STR) {
    int64_t len = pyrt_seq_len(&o);
    if (k.tag == PV_SLICE) {
      int64_t start, step, count;
      pyrt_slice_indices(&k, len, &start, &step, &count);
      if (o.tag == PV_STR) {
        Sb b = {0};
        for (int64_t i = 0; i < count; ++i) {
          PV c;
          pyrt_seq_item(&o, start + i * step, &c);
          const PyStr *cs = ptr_of(&c);
          sb_putn(&b, cs->s, (size_t)cs->len);
        }
        set_str(dst, b.p ? b.p : "", b.n);
        free(b.p);
      } else if (o.tag == PV_LIST) {
        PyList *l = new_list(count);
        for (int64_t i = 0; i < count; ++i) pyrt_seq_item(&o, start + i * step, &l->items[i]);
        set_list(dst, l);
      } else {
        PyTuple *t = new_tuple(count);
        for (int64_t i = 0; i < count; ++i) pyrt_seq_item(&o, start + i * step, &t->items[i]);
        set_tuple(dst, t);
      }
      return;
    }
    if (o.tag == PV_STR && !is_intlike(&k)) {
      pyrt_raise("TypeError", "string indices must be integers, not '%s'", pyrt_type_name(&k));
    }
    pyrt_seq_item(&o, seq_index(&o, &k, len), dst);
    return;
  }
  if (obj_getitem(dst, &o, &k)) return;
  pyrt_raise("TypeError", "'%s' object is not subscriptable", pyrt_type_name(&o));
}

void pyrt_setitem(PV *obj, PV *key, PV *value) {
  PV o = *obj, k = *key, v = *value;
  if (o.tag == PV_NDARRAY) {
    np_setitem(&o, &k, &v);
    return;
  }
  if (o.tag == PV_LIST) {
    PyList *l = ptr_of(&o);
    if (k.tag == PV_SLICE) {
      int64_t start, step, count;
      pyrt_slice_indices(&k, l->len, &start, &step, &count);
      if (step != 1) pyrt_raise("RuntimeError", "an extended slice assignment is not lowered yet");
      int64_t n = pyrt_seq_len(&v);
      PV *items = pyrt_alloc((size_t)(n ? n : 1) * sizeof(PV));
      for (int64_t i = 0; i < n; ++i) pyrt_seq_item(&v, i, &items[i]);
      int64_t newlen = l->len - count + n;
      PV *all = pyrt_alloc((size_t)(newlen > 4 ? newlen : 4) * sizeof(PV));
      int64_t lo = start < 0 ? 0 : start;
      memcpy(all, l->items, (size_t)lo * sizeof(PV));
      memcpy(all + lo, items, (size_t)n * sizeof(PV));
      memcpy(all + lo + n, l->items + lo + count, (size_t)(l->len - lo - count) * sizeof(PV));
      l->items = all;
      l->len = newlen;
      l->cap = newlen > 4 ? newlen : 4;
      return;
    }
    l->items[seq_index(&o, &k, l->len)] = v;
    return;
  }
  if (obj_setitem(&o, &k, &v)) return;
  pyrt_raise("TypeError", "'%s' object does not support item assignment", pyrt_type_name(&o));
}

void pyrt_getslice(PV *dst, PV *obj, PV *lo, PV *hi) {
  PV items[2] = {*lo, *hi}, s;
  pyrt_build_slice(&s, items, 2);
  pyrt_getitem(dst, obj, &s);
}

void pyrt_setslice(PV *obj, PV *lo, PV *hi, PV *value) {
  PV items[2] = {*lo, *hi}, s;
  pyrt_build_slice(&s, items, 2);
  pyrt_setitem(obj, &s, value);
}

/* ---- calls ---- */

void bind_args(const char *fname, const Args *a, const char *const *names, int nparam, int nreq, PV **out) {
  for (int k = 0; k < nparam; ++k) out[k] = NULL;
  long npos = a->npos;
  int star = -1;
  for (int k = 0; k < nparam; ++k) {
    if (names[k][0] == '*') star = k;
  }
  int fixed = star >= 0 ? star : nparam;
  if (npos > fixed && star < 0) {
    pyrt_raise("TypeError", "%s() takes %s%d positional argument%s but %ld were given", fname,
               nreq < fixed ? "from " : "", fixed, fixed == 1 ? "" : "s", npos);
  }
  for (long i = 0; i < npos && i < fixed; ++i) out[i] = &a->pos[i];
  if (star >= 0) {
    long extra = npos > fixed ? npos - fixed : 0;
    PyTuple *t = new_tuple(extra);
    for (long i = 0; i < extra; ++i) t->items[i] = a->pos[fixed + i];
    PV *tv = pyrt_alloc(sizeof(PV));
    set_tuple(tv, t);
    out[star] = tv;
  }
  for (long j = 0; j < a->nkw; ++j) {
    const PV *nm = &a->kwn->items[j];
    int found = -1;
    for (int k = 0; k < nparam; ++k) {
      if (k != star && str_eq(nm, names[k])) found = k;
    }
    if (found < 0) {
      pyrt_raise("TypeError", "%s() got an unexpected keyword argument '%s'", fname, ((const PyStr *)ptr_of(nm))->s);
    }
    if (out[found]) pyrt_raise("TypeError", "%s() got multiple values for argument '%s'", fname, names[found]);
    out[found] = &a->kwv[j];
  }
  for (int k = 0; k < nreq; ++k) {
    if (!out[k]) pyrt_raise("TypeError", "%s() missing required argument '%s' (pos %d)", fname, names[k], k + 1);
  }
}

void no_kwargs(const char *fname, const Args *a) {
  if (a->nkw) pyrt_raise("TypeError", "%s() takes no keyword arguments", fname);
}

static void builtin_print(const Args *a) {
  static const char *const names[] = {"*args", "sep", "end"};
  PV *p[3];
  bind_args("print", a, names, 3, 0, p);
  const char *sep = " ", *end = "\n";
  if (p[1] && p[1]->tag == PV_STR) sep = ((const PyStr *)ptr_of(p[1]))->s;
  if (p[2] && p[2]->tag == PV_STR) end = ((const PyStr *)ptr_of(p[2]))->s;
  const PyTuple *t = ptr_of(p[0]);
  Sb b = {0};
  for (int64_t i = 0; i < t->len; ++i) {
    if (i) sb_puts(&b, sep);
    pyrt_str_of(&b, &t->items[i]);
  }
  sb_puts(&b, end);
  fwrite(b.p, 1, b.n, stdout);
  free(b.p);
}

static void one_arg(const char *fname, const Args *a) {
  no_kwargs(fname, a);
  if (a->npos != 1) pyrt_raise("TypeError", "%s() takes exactly one argument (%ld given)", fname, a->npos);
}

static void builtin_minmax(PV *dst, const Args *a, int want_max) {
  const char *fname = want_max ? "max" : "min";
  no_kwargs(fname, a);
  if (a->npos == 0) pyrt_raise("TypeError", "%s expected at least 1 argument, got 0", fname);
  PV seq;
  if (a->npos == 1) {
    seq = a->pos[0];
  } else {
    PyTuple *t = new_tuple(a->npos);
    for (long i = 0; i < a->npos; ++i) t->items[i] = a->pos[i];
    set_tuple(&seq, t);
  }
  int64_t n = pyrt_seq_len(&seq);
  if (n == 0) pyrt_raise("ValueError", "%s() iterable argument is empty", fname);
  PV best;
  pyrt_seq_item(&seq, 0, &best);
  for (int64_t i = 1; i < n; ++i) {
    PV x, c;
    pyrt_seq_item(&seq, i, &x);
    pyrt_cmp(want_max ? 4 : 0, &c, &x, &best);
    if (truth(&c)) best = x;
  }
  *dst = best;
}

static void call_builtin(PV *dst, int64_t id, const Args *a) {
  const char *fname = id < NBUILTINS ? builtin_names[id] : obj_builtin_name((int)(id - NBUILTINS));
  switch (id) {
    case 0:
      builtin_print(a);
      set_none(dst);
      return;
    case 1: {   /* len */
      one_arg(fname, a);
      const PV *v = &a->pos[0];
      if (v->tag == PV_NDARRAY) {
        int64_t n = np_len(v);
        if (n < 0) pyrt_raise("TypeError", "len() of unsized object");
        set_int(dst, n);
        return;
      }
      if (!pyrt_is_seq(v) && v->tag != PV_STR && v->tag != PV_ITER && v->tag != PV_DICT && v->tag != PV_DICTVIEW) {
        pyrt_raise("TypeError", "object of type '%s' has no len()", pyrt_type_name(v));
      }
      set_int(dst, pyrt_seq_len(v));
      return;
    }
    case 2: {   /* abs */
      one_arg(fname, a);
      const PV *v = &a->pos[0];
      if (np_abs(dst, v)) return;
      if (is_intlike(v)) {
        if (v->a == INT64_MIN) overflow();
        set_int(dst, v->a < 0 ? -v->a : v->a);
      } else if (v->tag == PV_FLOAT) {
        set_float(dst, fabs(pv_float(v)));
      } else {
        pyrt_raise("TypeError", "bad operand type for abs(): '%s'", pyrt_type_name(v));
      }
      return;
    }
    case 3: {   /* float */
      no_kwargs(fname, a);
      if (a->npos == 0) {
        set_float(dst, 0.0);
        return;
      }
      if (a->npos != 1) pyrt_raise("TypeError", "float expected at most 1 argument, got %ld", a->npos);
      const PV *v = &a->pos[0];
      if (is_intlike(v)) set_float(dst, (double)v->a);
      else if (v->tag == PV_FLOAT) *dst = *v;
      else if (np_is_np(v)) set_float(dst, np_to_double(v, "float"));
      else if (v->tag == PV_STR) {
        const PyStr *s = ptr_of(v);
        char *end;
        double x = strtod(s->s, &end);
        while (*end == ' ' || *end == '\n' || *end == '\t') ++end;
        if (end == s->s || *end) {
          Sb b = {0};
          str_repr(&b, s);
          pyrt_raise("ValueError", "could not convert string to float: %s", b.p);
        }
        set_float(dst, x);
      } else {
        pyrt_raise("TypeError", "float() argument must be a string or a real number, not '%s'", pyrt_type_name(v));
      }
      return;
    }
    case 4: {   /* int */
      no_kwargs(fname, a);
      if (a->npos == 0) {
        set_int(dst, 0);
        return;
      }
      if (a->npos != 1) pyrt_raise("TypeError", "int() takes at most 2 arguments (%ld given)", a->npos);
      const PV *v = &a->pos[0];
      if (is_intlike(v)) {
        set_int(dst, v->a);
      } else if (v->tag == PV_FLOAT || np_is_np(v)) {
        double x;
        if (v->tag == PV_NPSCALAR && v->b != 2) {
          set_int(dst, v->a);
          return;
        }
        if (v->tag == PV_NDARRAY) {
          set_int(dst, np_to_int(v, "int"));
          return;
        }
        x = v->tag == PV_FLOAT ? pv_float(v) : np_to_double(v, "int");
        if (isnan(x)) pyrt_raise("ValueError", "cannot convert float NaN to integer");
        if (isinf(x)) pyrt_raise("OverflowError", "cannot convert float infinity to integer");
        if (x >= 9223372036854775808.0 || x < -9223372036854775808.0) overflow();
        set_int(dst, (int64_t)x);
      } else if (v->tag == PV_STR) {
        const PyStr *s = ptr_of(v);
        char *end;
        long long x = strtoll(s->s, &end, 10);
        if (end == s->s || *end) {
          Sb b = {0};
          str_repr(&b, s);
          pyrt_raise("ValueError", "invalid literal for int() with base 10: %s", b.p);
        }
        set_int(dst, x);
      } else {
        pyrt_raise("TypeError", "int() argument must be a string, a bytes-like object or a real number, not '%s'",
                   pyrt_type_name(v));
      }
      return;
    }
    case 5:   /* bool */
      no_kwargs(fname, a);
      set_bool(dst, a->npos ? truth(&a->pos[0]) : 0);
      return;
    case 6: {   /* str */
      no_kwargs(fname, a);
      Sb b = {0};
      if (a->npos) pyrt_str_of(&b, &a->pos[0]);
      set_str(dst, b.p ? b.p : "", b.n);
      free(b.p);
      return;
    }
    case 7:
    case 8: builtin_minmax(dst, a, id == 8); return;
    case 9: {   /* sum */
      static const char *const names[] = {"iterable", "start"};
      PV *p[2];
      bind_args("sum", a, names, 2, 1, p);
      PV acc;
      if (p[1]) acc = *p[1];
      else set_int(&acc, 0);
      int64_t n = pyrt_seq_len(p[0]);
      for (int64_t i = 0; i < n; ++i) {
        PV x;
        pyrt_seq_item(p[0], i, &x);
        pyrt_binop(0, &acc, &acc, &x);
      }
      *dst = acc;
      return;
    }
    case 10: {   /* round */
      static const char *const names[] = {"number", "ndigits"};
      PV *p[2];
      bind_args("round", a, names, 2, 1, p);
      const PV *v = p[0];
      const PV *nd = (p[1] && p[1]->tag != PV_NONE) ? p[1] : NULL;
      if (np_round(dst, v, nd)) return;
      if (is_intlike(v)) {
        if (nd && pyrt_index(nd) < 0) pyrt_raise("RuntimeError", "round() of an int to negative digits is not lowered yet");
        set_int(dst, v->a);
        return;
      }
      if (v->tag != PV_FLOAT) pyrt_raise("TypeError", "type %s doesn't define __round__ method", pyrt_type_name(v));
      double x = pv_float(v);
      if (!nd) {
        if (isnan(x)) pyrt_raise("ValueError", "cannot convert float NaN to integer");
        if (isinf(x)) pyrt_raise("OverflowError", "cannot convert float infinity to integer");
        double r = nearbyint(x);   /* the default rounding mode: half to even */
        if (r >= 9223372036854775808.0 || r < -9223372036854775808.0) overflow();
        set_int(dst, (int64_t)r);
        return;
      }
      int64_t n = pyrt_index(nd);
      if (!isfinite(x) || n > 308) {
        set_float(dst, x);
        return;
      }
      if (n < 0) pyrt_raise("RuntimeError", "round() to negative digits is not lowered yet");
      char buf[400];
      snprintf(buf, sizeof buf, "%.*f", (int)n, x);   /* glibc rounds the exact value, half to even, as Python's dtoa */
      set_float(dst, strtod(buf, NULL));
      return;
    }
    case 11:
    case 12: {   /* list, tuple */
      no_kwargs(fname, a);
      if (a->npos > 1) pyrt_raise("TypeError", "%s expected at most 1 argument, got %ld", fname, a->npos);
      int64_t n = a->npos ? pyrt_seq_len(&a->pos[0]) : 0;
      if (id == 11) {
        PyList *l = new_list(n);
        for (int64_t i = 0; i < n; ++i) pyrt_seq_item(&a->pos[0], i, &l->items[i]);
        set_list(dst, l);
      } else {
        PyTuple *t = new_tuple(n);
        for (int64_t i = 0; i < n; ++i) pyrt_seq_item(&a->pos[0], i, &t->items[i]);
        set_tuple(dst, t);
      }
      return;
    }
    case 13: {   /* enumerate: made at once, as a list of pairs */
      static const char *const names[] = {"iterable", "start"};
      PV *p[2];
      bind_args("enumerate", a, names, 2, 1, p);
      int64_t start = p[1] ? pyrt_index(p[1]) : 0;
      int64_t n = pyrt_seq_len(p[0]);
      PyList *l = new_list(n);
      for (int64_t i = 0; i < n; ++i) {
        PyTuple *t = new_tuple(2);
        set_int(&t->items[0], start + i);
        pyrt_seq_item(p[0], i, &t->items[1]);
        set_tuple(&l->items[i], t);
      }
      set_list(dst, l);
      return;
    }
    case 14: {   /* zip: made at once, as a list of tuples */
      no_kwargs(fname, a);
      int64_t n = INT64_MAX;
      for (long k = 0; k < a->npos; ++k) {
        int64_t len = pyrt_seq_len(&a->pos[k]);
        if (len < n) n = len;
      }
      if (a->npos == 0) n = 0;
      PyList *l = new_list(n);
      for (int64_t i = 0; i < n; ++i) {
        PyTuple *t = new_tuple(a->npos);
        for (long k = 0; k < a->npos; ++k) pyrt_seq_item(&a->pos[k], i, &t->items[k]);
        set_tuple(&l->items[i], t);
      }
      set_list(dst, l);
      return;
    }
    default: obj_call_builtin(dst, (int)(id - NBUILTINS), a); return;
  }
}

static int list_method_index(const char *name) {
  static const char *const names[] = {"append", "pop", "extend", "copy", "sort", "reverse", "insert", "index", "count",
                                      "remove"};
  for (int k = 0; k < 10; ++k) {
    if (!strcmp(names[k], name)) return k;
  }
  return -1;
}

static void call_list_method(PV *dst, const char *name, const PV *self, const Args *a) {
  PyList *l = ptr_of(self);
  int k = list_method_index(name);
  if (k == 4) {   /* sort(*, key=None, reverse=False) */
    static const char *const names[] = {"key", "reverse"};
    PV *p[2];
    if (a->npos) pyrt_raise("TypeError", "sort() takes no positional arguments");
    bind_args("sort", a, names, 2, 0, p);
    if (p[0] && p[0]->tag != PV_NONE) pyrt_raise("RuntimeError", "sort() with a key function is not lowered yet");
    obj_sort(l->items, l->len, p[1] ? truth(p[1]) : 0);
    set_none(dst);
    return;
  }
  no_kwargs(name, a);
  switch (k) {
    case 5:
      if (a->npos) pyrt_raise("TypeError", "list.reverse() takes no arguments (%ld given)", a->npos);
      for (int64_t i = 0; i < l->len / 2; ++i) {
        PV t = l->items[i];
        l->items[i] = l->items[l->len - 1 - i];
        l->items[l->len - 1 - i] = t;
      }
      set_none(dst);
      return;
    case 6: {
      if (a->npos != 2) pyrt_raise("TypeError", "insert expected 2 arguments, got %ld", a->npos);
      int64_t i = pyrt_index(&a->pos[0]);
      if (i < 0) i += l->len;
      if (i < 0) i = 0;
      if (i > l->len) i = l->len;
      PV v = a->pos[1];
      list_append(l, &v);
      memmove(l->items + i + 1, l->items + i, (size_t)(l->len - 1 - i) * sizeof(PV));
      l->items[i] = v;
      set_none(dst);
      return;
    }
    case 7:
    case 8:
    case 9: {
      if (a->npos != 1) pyrt_raise("TypeError", "%s expected 1 argument, got %ld", name, a->npos);
      int64_t cnt = 0;
      for (int64_t i = 0; i < l->len; ++i) {
        if (!pyrt_equal(&l->items[i], &a->pos[0])) continue;
        if (k == 7) {
          set_int(dst, i);
          return;
        }
        if (k == 9) {
          memmove(l->items + i, l->items + i + 1, (size_t)(l->len - i - 1) * sizeof(PV));
          --l->len;
          set_none(dst);
          return;
        }
        ++cnt;
      }
      if (k == 8) {
        set_int(dst, cnt);
        return;
      }
      if (k == 7) {
        Sb b = {0};
        pyrt_repr_of(&b, &a->pos[0]);
        pyrt_raise("ValueError", "%s is not in list", b.p);
      }
      pyrt_raise("ValueError", "list.remove(x): x not in list");
    }
    case 0:
      if (a->npos != 1) pyrt_raise("TypeError", "list.append() takes exactly one argument (%ld given)", a->npos);
      list_append(l, &a->pos[0]);
      set_none(dst);
      return;
    case 1: {
      if (a->npos > 1) pyrt_raise("TypeError", "pop expected at most 1 argument, got %ld", a->npos);
      if (l->len == 0) pyrt_raise("IndexError", "pop from empty list");
      int64_t i = a->npos ? pyrt_index(&a->pos[0]) : l->len - 1;
      if (i < 0) i += l->len;
      if (i < 0 || i >= l->len) pyrt_raise("IndexError", "pop index out of range");
      PV v = l->items[i];
      memmove(l->items + i, l->items + i + 1, (size_t)(l->len - i - 1) * sizeof(PV));
      --l->len;
      *dst = v;
      return;
    }
    case 2: {
      if (a->npos != 1) pyrt_raise("TypeError", "list.extend() takes exactly one argument (%ld given)", a->npos);
      PV list = *self;
      pyrt_list_extend(&list, &a->pos[0]);
      set_none(dst);
      return;
    }
    case 3: {
      PyList *c = new_list(l->len);
      memcpy(c->items, l->items, (size_t)l->len * sizeof(PV));
      set_list(dst, c);
      return;
    }
    default: pyrt_raise("AttributeError", "'list' object has no attribute '%s'", name);
  }
}

static int has_method(const PV *obj, const char *name) {
  if (obj->tag == PV_LIST) return list_method_index(name) >= 0;
  if (obj->tag == PV_STR || obj->tag == PV_DICT) return obj_has_method(obj, name);
  return np_has_method(obj, name);
}

static void call_method(PV *dst, const char *name, const PV *self, const Args *a) {
  if (self->tag == PV_LIST) call_list_method(dst, name, self, a);
  else if (self->tag == PV_STR || self->tag == PV_DICT) obj_call_method(dst, name, self, a);
  else np_call_method(dst, name, self, a);
}

static _Noreturn void no_attribute(const PV *obj, const char *name) {
  if (obj->tag == PV_MODULE) {
    pyrt_raise("AttributeError", "module '%s' has no attribute '%s'", module_name(obj->a), name);
  }
  pyrt_raise("AttributeError", "'%s' object has no attribute '%s'", pyrt_type_name(obj), name);
}

void pyrt_getattr(PV *dst, PV *obj, const char *name) {
  PV o = *obj;
  if (o.tag == PV_MODULE) {
    if (!np_module_attr(dst, o.a, name)) no_attribute(&o, name);
    return;
  }
  if (np_getattr(dst, &o, name)) return;
  if (is_number(&o) && (!strcmp(name, "real") || !strcmp(name, "imag"))) {
    if (name[0] == 'i') {
      if (o.tag == PV_FLOAT) set_float(dst, 0.0);
      else set_int(dst, 0);
    } else if (o.tag == PV_BOOL) {
      set_int(dst, o.a);
    } else {
      *dst = o;
    }
    return;
  }
  if (has_method(&o, name)) {
    PyBound *bm = pyrt_alloc(sizeof(PyBound));
    bm->name = name;
    bm->self = o;
    set_ptr(dst, PV_BOUND, bm);
    return;
  }
  no_attribute(&o, name);
}

void pyrt_load_method(PV *base, const char *name) {
  PV o = base[0];
  if (o.tag != PV_MODULE && has_method(&o, name)) {
    /* An unbound method: a is 0 and b is the name; the self is base[1]. */
    base[0].tag = PV_BOUND;
    base[0].a = 0;
    base[0].b = (int64_t)(intptr_t)name;
    base[0].c = 0;
    base[1] = o;
    return;
  }
  pyrt_getattr(&base[0], &o, name);
  base[1].tag = PV_UNBOUND;
  base[1].a = base[1].b = base[1].c = 0;
}

static void do_call(PV *base, long nargs, PV *kwnames) {
  PV callee = base[0];
  Args a;
  a.pos = &base[2];
  a.npos = nargs;
  a.kwn = NULL;
  a.nkw = 0;
  a.kwv = NULL;
  if (kwnames) {
    if (kwnames->tag != PV_TUPLE) pyrt_raise("SystemError", "pyrt_call_kw: keyword names are not a tuple");
    a.kwn = ptr_of(kwnames);
    a.nkw = a.kwn->len;
    a.npos = nargs - a.nkw;
    a.kwv = &base[2 + a.npos];
  }
  PV r;
  if (callee.tag == PV_BOUND) {
    const char *name;
    PV self;
    if (callee.a == 0) {
      name = (const char *)(intptr_t)callee.b;
      self = base[1];
    } else {
      const PyBound *bm = ptr_of(&callee);
      name = bm->name;
      self = bm->self;
    }
    call_method(&r, name, &self, &a);
  } else if (base[1].tag != PV_UNBOUND) {
    pyrt_raise("SystemError", "a call with a self that is not a method's");
  } else if (callee.tag == PV_BUILTIN) {
    call_builtin(&r, callee.a, &a);
  } else if (callee.tag == PV_NPFUNC) {
    np_call_func(&r, callee.a, &a);
  } else if (callee.tag == PV_DTYPE) {
    np_call_dtype(&r, &callee, &a);
  } else {
    pyrt_raise("TypeError", "'%s' object is not callable", pyrt_type_name(&callee));
  }
  base[0] = r;
}

void pyrt_call(PV *base, long nargs) { do_call(base, nargs, NULL); }
void pyrt_call_kw(PV *base, long nargs, PV *kwnames) {
  PV kw = *kwnames;
  do_call(base, nargs, &kw);
}

void pyrt_builtin(PV *dst, const char *name) {
  for (int k = 0; k < NBUILTINS; ++k) {
    if (!strcmp(builtin_names[k], name)) {
      dst->tag = PV_BUILTIN;
      dst->a = k;
      dst->b = dst->c = 0;
      return;
    }
  }
  int k = obj_builtin(name);
  if (k >= 0) {
    dst->tag = PV_BUILTIN;
    dst->a = NBUILTINS + k;
    dst->b = dst->c = 0;
    return;
  }
  pyrt_raise("NameError", "name '%s' is not defined", name);
}

void pyrt_import(PV *dst, const char *name, PV *fromlist) {
  dst->b = dst->c = 0;
  if (!strcmp(name, "numpy")) {
    dst->tag = PV_MODULE;
    dst->a = PYMOD_NUMPY;
    return;
  }
  if (!strcmp(name, "numpy.linalg") || !strcmp(name, "numpy.random")) {
    /* `import numpy.linalg` binds numpy; with a from-list (or `as`, which reads the attribute), the submodule */
    dst->tag = PV_MODULE;
    dst->a = fromlist->tag == PV_NONE ? PYMOD_NUMPY : name[6] == 'l' ? PYMOD_LINALG : PYMOD_RANDOM;
    return;
  }
  pyrt_raise("ModuleNotFoundError", "No module named '%s'", name);
}
