/* More of the CPython 3.13 runtime (tests/cpython/runtime/pyrt.h): dicts and their views, `in` and `is`, `del` of an
 * item, the format-spec mini-language (f-strings, format(), str.format) and printf-style `%` formatting, str's methods,
 * and the builtins sorted, reversed, any, all, dict and format. The messages are CPython 3.13's. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pyrt.h"
#include "pyrt_int.h"

static void *ptr_of(const PV *v) { return (void *)(intptr_t)v->a; }

static void set_ptr(PV *dst, int64_t tag, const void *p) {
  dst->tag = tag;
  dst->a = (int64_t)(intptr_t)p;
  dst->b = 0;
  dst->c = 0;
}

static int is_intlike(const PV *v) { return v->tag == PV_INT || v->tag == PV_BOOL; }

static void sb_to_str(PV *dst, Sb *b) {
  set_str(dst, b->p ? b->p : "", b->n);
  free(b->p);
}

/* ---- dicts ---- */

/* An insertion-ordered dict: the entries are dense (a deletion moves the later ones down and rebuilds the index), and the
 * index is an open-addressing table of entry numbers (-1 empty). */
typedef struct PyDict {
  int64_t len, cap;
  PV *keys, *vals;
  uint64_t *hashes;
  int64_t *index;
  int64_t icap;   /* a power of 2, more than twice len */
} PyDict;

static uint64_t mix(uint64_t h) {
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  return h;
}

/* A hash under which equal keys (1 == 1.0 == True == np.int64(1)) agree. */
static uint64_t hash_of(const PV *k) {
  switch (k->tag) {
    case PV_INT:
    case PV_BOOL: return mix((uint64_t)k->a);
    case PV_FLOAT:
    case PV_NPSCALAR: {
      double x;
      if (k->tag == PV_NPSCALAR && k->b != 2) return mix((uint64_t)k->a);
      memcpy(&x, &k->a, sizeof x);
      if (x == floor(x) && fabs(x) < 9.2e18) return mix((uint64_t)(int64_t)x);
      if (x != x) return mix((uint64_t)(intptr_t)k);   /* NaNs are equal only to themselves */
      uint64_t bits;
      memcpy(&bits, &x, sizeof bits);
      return mix(bits ^ 0x9e3779b97f4a7c15ULL);
    }
    case PV_NONE: return 0x6e6f6e65ULL;
    case PV_ELLIPSIS: return 0x656c6c69ULL;
    case PV_STR: {
      const PyStr *s = ptr_of(k);
      uint64_t h = 1469598103934665603ULL;
      for (int64_t i = 0; i < s->len; ++i) h = (h ^ (unsigned char)s->s[i]) * 1099511628211ULL;
      return mix(h);
    }
    case PV_TUPLE: {
      const PyTuple *t = ptr_of(k);
      uint64_t h = 0x345678ULL;
      for (int64_t i = 0; i < t->len; ++i) h = mix(h * 1000003ULL ^ hash_of(&t->items[i]));
      return h;
    }
    case PV_DTYPE: return mix((uint64_t)k->a * 31 + (uint64_t)k->b);
    case PV_LIST:
    case PV_DICT:
    case PV_DICTVIEW:
    case PV_NDARRAY:
    case PV_SLICE: pyrt_raise("TypeError", "unhashable type: '%s'", pyrt_type_name(k));
    default: return mix((uint64_t)k->a ^ ((uint64_t)k->tag << 56));
  }
}

static PyDict *new_dict(void) {
  PyDict *d = pyrt_alloc(sizeof(PyDict));
  d->cap = 4;
  d->keys = pyrt_alloc(4 * sizeof(PV));
  d->vals = pyrt_alloc(4 * sizeof(PV));
  d->hashes = pyrt_alloc(4 * sizeof(uint64_t));
  d->icap = 8;
  d->index = pyrt_alloc(8 * sizeof(int64_t));
  for (int64_t i = 0; i < 8; ++i) d->index[i] = -1;
  return d;
}

static void reindex(PyDict *d, int64_t icap) {
  free(d->index);
  d->icap = icap;
  d->index = pyrt_alloc((size_t)icap * sizeof(int64_t));
  for (int64_t i = 0; i < icap; ++i) d->index[i] = -1;
  for (int64_t e = 0; e < d->len; ++e) {
    uint64_t at = d->hashes[e] & (uint64_t)(icap - 1);
    while (d->index[at] >= 0) at = (at + 1) & (uint64_t)(icap - 1);
    d->index[at] = e;
  }
}

/* The slot of the index where key is (or where it would go), and its entry (-1 when absent). */
static int64_t find(const PyDict *d, const PV *key, uint64_t h, uint64_t *slot) {
  uint64_t at = h & (uint64_t)(d->icap - 1);
  for (;;) {
    int64_t e = d->index[at];
    if (e < 0) {
      if (slot) *slot = at;
      return -1;
    }
    if (d->hashes[e] == h && pyrt_equal(&d->keys[e], key)) {
      if (slot) *slot = at;
      return e;
    }
    at = (at + 1) & (uint64_t)(d->icap - 1);
  }
}

static PV *dict_lookup(const PyDict *d, const PV *key) {
  int64_t e = find(d, key, hash_of(key), NULL);
  return e < 0 ? NULL : &d->vals[e];
}

static void dict_set(PyDict *d, const PV *key, const PV *val) {
  uint64_t h = hash_of(key), slot;
  int64_t e = find(d, key, h, &slot);
  if (e >= 0) {
    d->vals[e] = *val;
    return;
  }
  if (d->len == d->cap) {
    d->cap *= 2;
    d->keys = realloc(d->keys, (size_t)d->cap * sizeof(PV));
    d->vals = realloc(d->vals, (size_t)d->cap * sizeof(PV));
    d->hashes = realloc(d->hashes, (size_t)d->cap * sizeof(uint64_t));
    if (!d->keys || !d->vals || !d->hashes) pyrt_raise("MemoryError", "out of memory");
  }
  e = d->len++;
  d->keys[e] = *key;
  d->vals[e] = *val;
  d->hashes[e] = h;
  d->index[slot] = e;
  if (d->len * 2 >= d->icap) reindex(d, d->icap * 2);
}

static int dict_del(PyDict *d, const PV *key, PV *old) {
  int64_t e = find(d, key, hash_of(key), NULL);
  if (e < 0) return 0;
  if (old) *old = d->vals[e];
  int64_t rest = d->len - e - 1;
  memmove(d->keys + e, d->keys + e + 1, (size_t)rest * sizeof(PV));
  memmove(d->vals + e, d->vals + e + 1, (size_t)rest * sizeof(PV));
  memmove(d->hashes + e, d->hashes + e + 1, (size_t)rest * sizeof(uint64_t));
  --d->len;
  reindex(d, d->icap);
  return 1;
}

static _Noreturn void key_error(const PV *key) {
  Sb b = {0};
  pyrt_repr_of(&b, key);
  pyrt_raise("KeyError", "%s", b.p);
}

static PyDict *dict_copy(const PyDict *s) {
  PyDict *d = new_dict();
  for (int64_t i = 0; i < s->len; ++i) dict_set(d, &s->keys[i], &s->vals[i]);
  return d;
}

/* Adds the pairs of src (a dict, or an iterable of pairs) to d. */
static void dict_update(PyDict *d, const PV *src, const char *fname) {
  if (src->tag == PV_DICT) {
    const PyDict *s = ptr_of(src);
    for (int64_t i = 0; i < s->len; ++i) dict_set(d, &s->keys[i], &s->vals[i]);
    return;
  }
  int64_t n = pyrt_seq_len(src);
  for (int64_t i = 0; i < n; ++i) {
    PV item;
    pyrt_seq_item(src, i, &item);
    if (!pyrt_is_seq(&item) && item.tag != PV_STR && item.tag != PV_NDARRAY) {
      pyrt_raise("TypeError", "cannot convert dictionary update sequence element #%lld to a sequence", (long long)i);
    }
    int64_t len = pyrt_seq_len(&item);
    if (len != 2) {
      pyrt_raise("ValueError", "dictionary update sequence element #%lld has length %lld; 2 is required", (long long)i,
                 (long long)len);
    }
    PV k, v;
    pyrt_seq_item(&item, 0, &k);
    pyrt_seq_item(&item, 1, &v);
    dict_set(d, &k, &v);
  }
  (void)fname;
}

void pyrt_build_map(PV *dst, PV *items, long n) {
  PyDict *d = new_dict();
  for (long i = 0; i < n; ++i) dict_set(d, &items[2 * i], &items[2 * i + 1]);
  set_ptr(dst, PV_DICT, d);
}

void pyrt_build_const_key_map(PV *dst, PV *items, long n) {
  PV keys = items[n];
  const PyTuple *t = ptr_of(&keys);
  PyDict *d = new_dict();
  for (long i = 0; i < n; ++i) dict_set(d, &t->items[i], &items[i]);
  set_ptr(dst, PV_DICT, d);
}

void pyrt_map_add(PV *dict, PV *key, PV *value) {
  PV k = *key, v = *value;
  dict_set(ptr_of(dict), &k, &v);
}

void pyrt_dict_update(PV *dict, PV *src) {
  PV s = *src;
  if (s.tag != PV_DICT) pyrt_raise("TypeError", "'%s' object is not a mapping", pyrt_type_name(&s));
  dict_update(ptr_of(dict), &s, "update");
}

void pyrt_list_append(PV *list, PV *value) {
  PV v = *value;
  list_append(ptr_of(list), &v);
}

int64_t obj_len(const PV *v) {
  const PyDict *d = ptr_of(v);
  return d->len;
}

void obj_item(const PV *v, int64_t i, PV *dst) {
  const PyDict *d = ptr_of(v);
  int kind = v->tag == PV_DICT ? 0 : (int)v->b;
  if (kind == 0) {
    *dst = d->keys[i];
  } else if (kind == 1) {
    *dst = d->vals[i];
  } else {
    PyTuple *t = new_tuple(2);
    t->items[0] = d->keys[i];
    t->items[1] = d->vals[i];
    set_tuple(dst, t);
  }
}

void obj_repr(Sb *b, const PV *v) {
  const PyDict *d = ptr_of(v);
  if (v->tag == PV_DICT) {
    sb_putc(b, '{');
    for (int64_t i = 0; i < d->len; ++i) {
      if (i) sb_puts(b, ", ");
      pyrt_repr_of(b, &d->keys[i]);
      sb_puts(b, ": ");
      pyrt_repr_of(b, &d->vals[i]);
    }
    sb_putc(b, '}');
    return;
  }
  static const char *const names[] = {"dict_keys", "dict_values", "dict_items"};
  sb_puts(b, names[v->b]);
  sb_puts(b, "([");
  for (int64_t i = 0; i < d->len; ++i) {
    if (i) sb_puts(b, ", ");
    PV item;
    obj_item(v, i, &item);
    pyrt_repr_of(b, &item);
  }
  sb_puts(b, "])");
}

int obj_equal(const PV *a, const PV *b) {
  const PyDict *x = ptr_of(a), *y = ptr_of(b);
  if (a->tag == PV_DICTVIEW) {
    if (a->b != b->b || x->len != y->len) return 0;
    if (a->b == 1) return a->a == b->a;   /* values views compare by identity */
    for (int64_t i = 0; i < x->len; ++i) {
      PV item, *v;
      obj_item(a, i, &item);
      if (a->b == 0) {
        if (!dict_lookup(y, &item)) return 0;
      } else {
        if (!(v = dict_lookup(y, &x->keys[i])) || !pyrt_equal(v, &x->vals[i])) return 0;
      }
    }
    return 1;
  }
  if (x->len != y->len) return 0;
  for (int64_t i = 0; i < x->len; ++i) {
    PV *v = dict_lookup(y, &x->keys[i]);
    if (!v || !pyrt_equal(v, &x->vals[i])) return 0;
  }
  return 1;
}

int obj_getitem(PV *dst, const PV *obj, const PV *key) {
  if (obj->tag != PV_DICT) return 0;
  PV *v = dict_lookup(ptr_of(obj), key);
  if (!v) key_error(key);
  *dst = *v;
  return 1;
}

int obj_setitem(const PV *obj, const PV *key, const PV *value) {
  if (obj->tag != PV_DICT) return 0;
  dict_set(ptr_of(obj), key, value);
  return 1;
}

void pyrt_delitem(PV *obj, PV *key) {
  PV o = *obj, k = *key;
  if (o.tag == PV_DICT) {
    if (!dict_del(ptr_of(&o), &k, NULL)) key_error(&k);
    return;
  }
  if (o.tag == PV_LIST) {
    PyList *l = ptr_of(&o);
    if (k.tag == PV_SLICE) {
      int64_t start, step, count;
      pyrt_slice_indices(&k, l->len, &start, &step, &count);
      if (count <= 0) return;
      if (step < 0) {
        start += (count - 1) * step;
        step = -step;
      }
      char *gone = pyrt_alloc((size_t)l->len);
      for (int64_t i = 0; i < count; ++i) gone[start + i * step] = 1;
      int64_t w = 0;
      for (int64_t i = 0; i < l->len; ++i) {
        if (!gone[i]) l->items[w++] = l->items[i];
      }
      l->len = w;
      free(gone);
      return;
    }
    if (!is_intlike(&k) && !(k.tag == PV_NPSCALAR && k.b != 2)) {
      pyrt_raise("TypeError", "list indices must be integers or slices, not %s", pyrt_type_name(&k));
    }
    int64_t i = pyrt_index(&k);
    if (i < 0) i += l->len;
    if (i < 0 || i >= l->len) pyrt_raise("IndexError", "list assignment index out of range");
    memmove(l->items + i, l->items + i + 1, (size_t)(l->len - i - 1) * sizeof(PV));
    --l->len;
    return;
  }
  if (o.tag == PV_NDARRAY) pyrt_raise("ValueError", "cannot delete array elements");
  pyrt_raise("TypeError", "'%s' object doesn't support item deletion", pyrt_type_name(&o));
}

/* ---- in, is ---- */

static int contains(const PV *cont, const PV *item) {
  switch (cont->tag) {
    case PV_DICT: return dict_lookup(ptr_of(cont), item) != NULL;
    case PV_DICTVIEW: {
      const PyDict *d = ptr_of(cont);
      if (cont->b == 0) return dict_lookup(d, item) != NULL;
      if (cont->b == 2) {
        if (item->tag != PV_TUPLE || ((const PyTuple *)ptr_of(item))->len != 2) return 0;
        const PyTuple *t = ptr_of(item);
        PV *v = dict_lookup(d, &t->items[0]);
        return v && pyrt_equal(v, &t->items[1]);
      }
      for (int64_t i = 0; i < d->len; ++i) {
        if (pyrt_equal(&d->vals[i], item)) return 1;
      }
      return 0;
    }
    case PV_STR: {
      if (item->tag != PV_STR) {
        pyrt_raise("TypeError", "'in <string>' requires string as left operand, not %s", pyrt_type_name(item));
      }
      const PyStr *h = ptr_of(cont), *n = ptr_of(item);
      if (n->len == 0) return 1;
      for (int64_t i = 0; i + n->len <= h->len; ++i) {
        if (!memcmp(h->s + i, n->s, (size_t)n->len)) return 1;
      }
      return 0;
    }
    case PV_ITER: {   /* a range */
      if (!is_intlike(item)) break;
      int64_t x = item->a, start = cont->a, stop = cont->b, step = cont->c;
      if (step > 0 ? (x < start || x >= stop) : (x > start || x <= stop)) return 0;
      return (x - start) % step == 0;
    }
    case PV_NDARRAY: {
      PV eq, r, self;
      np_cmp(2, &eq, (PV *)cont, (PV *)item);
      Args a = {NULL, 0, NULL, NULL, 0};
      self = eq;
      if (self.tag != PV_NDARRAY) return pyrt_truth(&self);
      np_call_method(&r, "any", &self, &a);
      return pyrt_truth(&r);
    }
    case PV_LIST:
    case PV_TUPLE: break;
    default: pyrt_raise("TypeError", "argument of type '%s' is not iterable", pyrt_type_name(cont));
  }
  int64_t n = pyrt_seq_len(cont);
  for (int64_t i = 0; i < n; ++i) {
    PV x;
    pyrt_seq_item(cont, i, &x);
    if (pyrt_equal(&x, item)) return 1;
  }
  return 0;
}

void pyrt_contains(PV *dst, PV *item, PV *cont, long invert) {
  PV i = *item, c = *cont;
  int r = contains(&c, &i);
  set_bool(dst, invert ? !r : r);
}

void pyrt_is(PV *dst, PV *a, PV *b, long invert) {
  /* identity: the words that carry the value for the tag (the lowering stores only the tag and the first word of a
   * constant, so the rest of a slot may be stale) */
  int r = a->tag == b->tag;
  switch (a->tag) {
    case PV_NONE:
    case PV_ELLIPSIS:
    case PV_UNBOUND: break;
    case PV_NPSCALAR:
    case PV_DTYPE:
    case PV_DICTVIEW: r = r && a->a == b->a && a->b == b->b; break;
    case PV_ITER: r = r && a->a == b->a && a->b == b->b && a->c == b->c; break;
    default: r = r && a->a == b->a; break;
  }
  set_bool(dst, invert ? !r : r);
}

/* ---- the format-spec mini-language ---- */

typedef struct Spec {
  char fill, align, sign, group, type;
  int z, alt, zero;
  int64_t width, prec;   /* -1: not given */
} Spec;

static int64_t utf8_chars(const char *s, size_t n) {
  int64_t k = 0;
  for (size_t i = 0; i < n; ++i) k += ((unsigned char)s[i] & 0xc0) != 0x80;
  return k;
}

static void parse_spec(const char *s, size_t n, Spec *o, const char *tname) {
  size_t i = 0;
  int fill_given = 0;
  memset(o, 0, sizeof *o);
  o->fill = ' ';
  o->width = o->prec = -1;
  if (n >= 2 && strchr("<>=^", s[1])) {
    fill_given = 1;
    o->fill = s[0];
    o->align = s[1];
    i = 2;
  } else if (n >= 1 && strchr("<>=^", s[0])) {
    o->align = s[0];
    i = 1;
  }
  if (i < n && (s[i] == '+' || s[i] == '-' || s[i] == ' ')) o->sign = s[i++];
  if (i < n && s[i] == 'z') {
    o->z = 1;
    ++i;
  }
  if (i < n && s[i] == '#') {
    o->alt = 1;
    ++i;
  }
  if (i < n && s[i] == '0') {
    o->zero = 1;
    ++i;
  }
  if (i < n && s[i] >= '0' && s[i] <= '9') {
    o->width = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') o->width = o->width * 10 + (s[i++] - '0');
  }
  if (i < n && (s[i] == ',' || s[i] == '_')) o->group = s[i++];
  if (i < n && (s[i] == ',' || s[i] == '_')) pyrt_raise("ValueError", "Cannot specify both ',' and '_'.");
  if (i < n && s[i] == '.') {
    ++i;
    if (i >= n || s[i] < '0' || s[i] > '9') pyrt_raise("ValueError", "Format specifier missing precision");
    o->prec = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') o->prec = o->prec * 10 + (s[i++] - '0');
  }
  if (n - i > 1) pyrt_raise("ValueError", "Invalid format specifier '%.*s' for object of type '%s'", (int)n, s, tname);
  if (i < n) o->type = s[i];
  if (o->zero) {   /* '0': zero fill unless a fill was given, and '=' unless an alignment was */
    if (!fill_given) o->fill = '0';
  }
}

/* Writes sign + prefix + body into out, padded to the width (numbers: default right alignment). */
static void pad(Sb *out, const Spec *sp, const char *sign, const char *prefix, const char *body, size_t blen,
                char default_align) {
  size_t sl = strlen(sign), pl = strlen(prefix);
  int64_t len = (int64_t)(sl + pl) + utf8_chars(body, blen);
  int64_t fillc = sp->width > len ? sp->width - len : 0;
  char al = sp->align ? sp->align : sp->zero && default_align == '>' ? '=' : default_align;
  int64_t left = 0, right = 0;
  if (al == '<') right = fillc;
  else if (al == '^') {
    left = fillc / 2;
    right = fillc - left;
  } else left = fillc;
  if (al != '=') for (int64_t k = 0; k < left; ++k) sb_putc(out, sp->fill);
  sb_puts(out, sign);
  sb_puts(out, prefix);
  if (al == '=') for (int64_t k = 0; k < left; ++k) sb_putc(out, sp->fill);
  sb_putn(out, body, blen);
  for (int64_t k = 0; k < right; ++k) sb_putc(out, sp->fill);
}

/* Inserts the grouping character into the digits ds[0..n) every `every` digits; when zero padding (fill '0', align '='),
 * the digits are first padded with zeros up to minw characters, as CPython does. */
static void group_digits(Sb *out, const char *ds, size_t n, char g, int every, int64_t minw) {
  int64_t nd = (int64_t)n;
  if (minw > 0) {
    /* the smallest digit count d >= n whose grouped width d + (d - 1) / every reaches minw */
    while (nd + (nd - 1) / every < minw) ++nd;
  }
  for (int64_t i = 0; i < nd; ++i) {
    int64_t from_right = nd - i;
    char c = i < nd - (int64_t)n ? '0' : ds[i - (nd - (int64_t)n)];
    sb_putc(out, c);
    if (from_right > 1 && (from_right - 1) % every == 0) sb_putc(out, g);
  }
}

static const char *sign_of(int neg, char sign) {
  if (neg) return "-";
  if (sign == '+') return "+";
  if (sign == ' ') return " ";
  return "";
}

static void format_float(Sb *out, double x, const Spec *sp0, const char *tname);

static void format_int(Sb *out, int64_t v, const Spec *sp, const char *tname) {
  char t = sp->type;
  if (t == 'e' || t == 'E' || t == 'f' || t == 'F' || t == 'g' || t == 'G' || t == '%') {
    format_float(out, (double)v, sp, tname);
    return;
  }
  if (t && !strchr("bcdoxXn", t)) pyrt_raise("ValueError", "Unknown format code '%c' for object of type '%s'", t, tname);
  if (sp->prec >= 0) pyrt_raise("ValueError", "Precision not allowed in integer format specifier");
  if (sp->z) pyrt_raise("ValueError", "Negative zero coercion (z) not allowed in integer format specifier");
  if (t == 'c') {
    if (sp->sign) pyrt_raise("ValueError", "Sign not allowed with integer format specifier 'c'");
    if (sp->alt) pyrt_raise("ValueError", "Alternate form (#) not allowed with integer format specifier 'c'");
    if (v < 0 || v > 0x10ffff) pyrt_raise("OverflowError", "%%c arg not in range(0x110000)");
    char buf[5];
    size_t n = 0;
    if (v < 0x80) buf[n++] = (char)v;
    else if (v < 0x800) {
      buf[n++] = (char)(0xc0 | (v >> 6));
      buf[n++] = (char)(0x80 | (v & 0x3f));
    } else if (v < 0x10000) {
      buf[n++] = (char)(0xe0 | (v >> 12));
      buf[n++] = (char)(0x80 | ((v >> 6) & 0x3f));
      buf[n++] = (char)(0x80 | (v & 0x3f));
    } else {
      buf[n++] = (char)(0xf0 | (v >> 18));
      buf[n++] = (char)(0x80 | ((v >> 12) & 0x3f));
      buf[n++] = (char)(0x80 | ((v >> 6) & 0x3f));
      buf[n++] = (char)(0x80 | (v & 0x3f));
    }
    pad(out, sp, "", "", buf, n, '>');
    return;
  }
  int base = t == 'b' ? 2 : t == 'o' ? 8 : (t == 'x' || t == 'X') ? 16 : 10;
  if (sp->group == ',' && base != 10) pyrt_raise("ValueError", "Cannot specify ',' with '%c'.", t);
  if (t == 'n' && sp->group) pyrt_raise("ValueError", "Cannot specify ',' with 'n'.");
  uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  char ds[72];
  int n = 0;
  const char *dig = t == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
  do {
    ds[n++] = dig[u % (uint64_t)base];
    u /= (uint64_t)base;
  } while (u);
  for (int i = 0; i < n / 2; ++i) {
    char c = ds[i];
    ds[i] = ds[n - 1 - i];
    ds[n - 1 - i] = c;
  }
  const char *prefix = "";
  if (sp->alt) prefix = base == 2 ? "0b" : base == 8 ? "0o" : base == 16 ? (t == 'X' ? "0X" : "0x") : "";
  const char *sign = sign_of(v < 0, sp->sign);
  if (sp->group) {
    Sb g = {0};
    int64_t minw = 0;
    if (sp->fill == '0' && (sp->align == '=' || (!sp->align && sp->zero)) && sp->width > 0) minw = sp->width - (int64_t)(strlen(sign) + strlen(prefix));
    group_digits(&g, ds, (size_t)n, sp->group, base == 10 ? 3 : 4, minw);
    pad(out, sp, sign, prefix, g.p, g.n, '>');
    free(g.p);
    return;
  }
  pad(out, sp, sign, prefix, ds, (size_t)n, '>');
}

/* A float's text for one presentation type (no sign; x >= 0 or a NaN): 'r' is repr's. */
static void float_body(Sb *b, double x, char t, int64_t prec, int alt, int add_dot0) {
  char up = t == 'E' || t == 'F' || t == 'G';
  if (isinf(x) || isnan(x)) {
    sb_puts(b, isnan(x) ? (up ? "NAN" : "nan") : (up ? "INF" : "inf"));
    return;
  }
  if (t == 'r') {
    size_t at = b->n;
    pyrt_float_repr(b, x);
    if (alt && isfinite(x) && !memchr(b->p + at, '.', b->n - at)) {   /* '#': the repr keeps a point (5.e-324) */
      char *e = memchr(b->p + at, 'e', b->n - at);
      size_t pos = e ? (size_t)(e - b->p) : b->n;
      sb_putc(b, 0);
      memmove(b->p + pos + 1, b->p + pos, b->n - 1 - pos);
      b->p[pos] = '.';
    }
    return;
  }
  if (add_dot0) {
    /* no type with a precision: 'g', but the exponent form starts one digit sooner (at exponent >= p - 1), and a fixed
     * result keeps a digit after the point */
    int p = prec ? (int)prec : 1;
    char e[64];
    snprintf(e, sizeof e, "%.*e", p - 1, x);
    int X = atoi(strchr(e, 'e') + 1);
    char buf[400];
    if (X < -4 || X >= p - 1) {
      snprintf(buf, sizeof buf, alt ? "%#.*e" : "%.*e", p - 1, x);
      if (!alt && memchr(buf, '.', (size_t)(strchr(buf, 'e') - buf))) {   /* strip the mantissa's trailing zeros */
        char *ep = strchr(buf, 'e'), *q = ep;
        while (q > buf && q[-1] == '0') --q;
        if (q > buf && q[-1] == '.') --q;
        memmove(q, ep, strlen(ep) + 1);
      }
    } else {
      snprintf(buf, sizeof buf, "%#.*f", p - 1 - X, x);
      if (!alt) {
        char *q = buf + strlen(buf);
        while (q > buf && q[-1] == '0') --q;
        *q = 0;
      }
      size_t n = strlen(buf);
      if (buf[n - 1] == '.') strcpy(buf + n, "0");
    }
    sb_puts(b, buf);
    return;
  }
  char lt = (char)(up ? t + ('a' - 'A') : t);
  char fmt[16];
  snprintf(fmt, sizeof fmt, "%%%s.*%c", alt ? "#" : "", up ? t : lt);
  int p = (int)prec;
  if (lt == 'g' && p == 0) p = 1;
  int need = snprintf(NULL, 0, fmt, p, x);
  char *buf = pyrt_alloc((size_t)need + 1);
  snprintf(buf, (size_t)need + 1, fmt, p, x);
  sb_puts(b, buf);
  free(buf);
}

static void format_float(Sb *out, double x, const Spec *sp0, const char *tname) {
  Spec sp = *sp0;
  char t = sp.type;
  if (t == 'n') t = 'g';
  if (t && !strchr("eEfFgG%", t)) pyrt_raise("ValueError", "Unknown format code '%c' for object of type '%s'", t, tname);
  int add_dot0 = 0;
  int64_t prec = sp.prec;
  if (!t) {
    if (prec < 0) {
      t = 'r';
    } else {
      t = 'g';
      add_dot0 = 1;
    }
  } else if (prec < 0) {
    prec = 6;
  }
  int pct = t == '%';
  if (pct) {
    x *= 100;
    t = 'f';
  }
  int neg = signbit(x) && !isnan(x);
  Sb body = {0};
  float_body(&body, fabs(x), t, prec, sp.alt, add_dot0);
  if (pct) sb_putc(&body, '%');
  if (neg && sp.z && isfinite(x)) {
    int nonzero = 0;
    for (size_t i = 0; i < body.n && body.p[i] != 'e' && body.p[i] != 'E'; ++i) nonzero |= body.p[i] >= '1' && body.p[i] <= '9';
    if (!nonzero) neg = 0;
  }
  const char *sign = sign_of(neg, sp.sign);
  if (sp.group && isfinite(x)) {
    size_t ni = 0;
    while (ni < body.n && body.p[ni] >= '0' && body.p[ni] <= '9') ++ni;
    Sb g = {0};
    int64_t minw = 0;
    if (sp.fill == '0' && (sp.align == '=' || (!sp.align && sp.zero)) && sp.width > 0) minw = sp.width - (int64_t)strlen(sign) - (int64_t)(body.n - ni);
    group_digits(&g, body.p, ni, sp.group, 3, minw);
    sb_putn(&g, body.p + ni, body.n - ni);
    pad(out, &sp, sign, "", g.p, g.n, '>');
    free(g.p);
  } else {
    pad(out, &sp, sign, "", body.p ? body.p : "", body.n, '>');
  }
  free(body.p);
}

static void format_str(Sb *out, const char *s, size_t n, const Spec *sp) {
  if (sp->type && sp->type != 's') pyrt_raise("ValueError", "Unknown format code '%c' for object of type 'str'", sp->type);
  if (sp->sign) pyrt_raise("ValueError", "Sign not allowed in string format specifier");
  if (sp->alt) pyrt_raise("ValueError", "Alternate form (#) not allowed in string format specifier");
  if (sp->z) pyrt_raise("ValueError", "Negative zero coercion (z) not allowed in format specifier");
  if (sp->group) pyrt_raise("ValueError", "Cannot specify '%c' with 's'.", sp->group);
  if (sp->align == '=') pyrt_raise("ValueError", "'=' alignment not allowed in string format specifier");
  if (sp->prec >= 0) {
    size_t i = 0;
    int64_t k = 0;
    while (i < n) {
      if (((unsigned char)s[i] & 0xc0) != 0x80) {
        if (k == sp->prec) break;
        ++k;
      }
      ++i;
    }
    n = i;
  }
  pad(out, sp, "", "", s, n, '<');
}

/* format(v, spec) into out. */
static void format_value(Sb *out, const PV *v, const char *spec, size_t sn) {
  if (sn == 0) {
    pyrt_str_of(out, v);
    return;
  }
  Spec sp;
  switch (v->tag) {
    case PV_INT:
    case PV_BOOL:
      parse_spec(spec, sn, &sp, pyrt_type_name(v));
      format_int(out, v->a, &sp, pyrt_type_name(v));
      return;
    case PV_FLOAT:
      parse_spec(spec, sn, &sp, "float");
      format_float(out, pv_float(v), &sp, "float");
      return;
    case PV_NPSCALAR:
      if (v->b == 2) {
        double x;
        memcpy(&x, &v->a, sizeof x);
        parse_spec(spec, sn, &sp, "numpy.float64");
        format_float(out, x, &sp, "float");
      } else {
        parse_spec(spec, sn, &sp, v->b == 1 ? "numpy.int64" : "bool");
        format_int(out, v->a, &sp, v->b == 1 ? "int" : "bool");
      }
      return;
    case PV_STR: {
      const PyStr *s = ptr_of(v);
      parse_spec(spec, sn, &sp, "str");
      format_str(out, s->s, (size_t)s->len, &sp);
      return;
    }
    case PV_NDARRAY:
      if (np_len(v) < 0) {   /* a 0-d array formats as its item */
        PV item;
        np_item(v, 0, &item);
        format_value(out, &item, spec, sn);
        return;
      }
      pyrt_raise("TypeError", "unsupported format string passed to numpy.ndarray.__format__");
    default: pyrt_raise("TypeError", "unsupported format string passed to %s.__format__", pyrt_type_name(v));
  }
}

void pyrt_convert(PV *dst, PV *v, long conv) {
  Sb b = {0};
  if (conv == 2) pyrt_repr_of(&b, v);
  else pyrt_str_of(&b, v);
  sb_to_str(dst, &b);
}

void pyrt_format(PV *dst, PV *v, PV *spec) {
  PV val = *v;
  if (spec->tag == PV_UNBOUND) spec = NULL;   /* FORMAT_SIMPLE */
  if (!spec && val.tag == PV_STR) return;
  Sb b = {0};
  if (spec) {
    if (spec->tag != PV_STR) pyrt_raise("TypeError", "format() argument 2 must be str, not %s", pyrt_type_name(spec));
    const PyStr *s = ptr_of(spec);
    format_value(&b, &val, s->s, (size_t)s->len);
  } else {
    format_value(&b, &val, "", 0);
  }
  sb_to_str(dst, &b);
}

void pyrt_build_string(PV *dst, PV *items, long n) {
  Sb b = {0};
  for (long i = 0; i < n; ++i) {
    const PyStr *s = ptr_of(&items[i]);
    sb_putn(&b, s->s, (size_t)s->len);
  }
  sb_to_str(dst, &b);
}

/* str % args: printf-style formatting. */
void obj_str_mod(PV *dst, const PV *fmtv, const PV *args) {
  const PyStr *f = ptr_of(fmtv);
  PV one = *args;
  const PV *items = &one;
  int64_t nitems = 1;
  if (args->tag == PV_TUPLE) {
    const PyTuple *t = ptr_of(args);
    items = t->items;
    nitems = t->len;
  }
  const PyDict *map = args->tag == PV_DICT ? ptr_of(args) : NULL;
  int64_t next = 0;
  Sb out = {0};
  for (int64_t i = 0; i < f->len; ++i) {
    char c = f->s[i];
    if (c != '%') {
      sb_putc(&out, c);
      continue;
    }
    if (++i >= f->len) pyrt_raise("ValueError", "incomplete format");
    const PV *arg = NULL;
    if (f->s[i] == '(') {
      int64_t j = i + 1;
      while (j < f->len && f->s[j] != ')') ++j;
      if (!map) pyrt_raise("TypeError", "format requires a mapping");
      PV key;
      set_str(&key, f->s + i + 1, (size_t)(j - i - 1));
      arg = dict_lookup(map, &key);
      if (!arg) key_error(&key);
      i = j + 1;
    }
    Spec sp;
    memset(&sp, 0, sizeof sp);
    sp.fill = ' ';
    sp.width = sp.prec = -1;
    int left = 0, zero = 0;
    for (; i < f->len && strchr("-+ #0", f->s[i]); ++i) {
      switch (f->s[i]) {
        case '-': left = 1; break;
        case '+': sp.sign = '+'; break;
        case ' ': if (sp.sign != '+') sp.sign = ' '; break;
        case '#': sp.alt = 1; break;
        default: zero = 1; break;
      }
    }
    if (i < f->len && f->s[i] == '*') pyrt_raise("RuntimeError", "a '*' width in %% formatting is not lowered yet");
    if (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') {
      sp.width = 0;
      while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') sp.width = sp.width * 10 + (f->s[i++] - '0');
    }
    if (i < f->len && f->s[i] == '.') {
      sp.prec = 0;
      ++i;
      while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') sp.prec = sp.prec * 10 + (f->s[i++] - '0');
    }
    while (i < f->len && strchr("hlL", f->s[i])) ++i;
    if (i >= f->len) pyrt_raise("ValueError", "incomplete format");
    char t = f->s[i];
    if (t == '%') {
      sb_putc(&out, '%');
      continue;
    }
    if (!arg) {
      if (map) arg = args;
      else if (next >= nitems) pyrt_raise("TypeError", "not enough arguments for format string");
      else arg = &items[next++];
    }
    sp.align = left ? '<' : '>';
    if (zero && !left && strchr("diuoxXeEfFgG", t)) {
      sp.fill = '0';
      sp.align = '=';
    }
    PV v = *arg;
    switch (t) {
      case 'd': case 'i': case 'u': {
        int64_t x;
        if (is_intlike(&v)) x = v.a;
        else if (v.tag == PV_FLOAT) {
          double d = pv_float(&v);
          if (!isfinite(d)) pyrt_raise(isnan(d) ? "ValueError" : "OverflowError", "cannot convert float %s to integer",
                                       isnan(d) ? "NaN" : "infinity");
          if (d >= 9223372036854775808.0 || d < -9223372036854775808.0) {
            pyrt_raise("RuntimeError", "integer result beyond 64 bits (bignums are not lowered yet)");
          }
          x = (int64_t)d;
        } else if (v.tag == PV_NPSCALAR) x = v.b == 2 ? (int64_t)np_to_double(&v, "int") : v.a;
        else pyrt_raise("TypeError", "%%%c format: a real number is required, not %s", t, pyrt_type_name(&v));
        /* the digits, zero-extended to the precision (%.3d of 5 is 005) */
        uint64_t u = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        char ds[96];
        int nd = snprintf(ds, sizeof ds, "%0*llu", sp.prec > 0 && sp.prec < 90 ? (int)sp.prec : 1, (unsigned long long)u);
        pad(&out, &sp, sign_of(x < 0, sp.sign), "", ds, (size_t)nd, '>');
        break;
      }
      case 'x': case 'X': case 'o': {
        if (!is_intlike(&v) && !(v.tag == PV_NPSCALAR && v.b != 2)) {
          pyrt_raise("TypeError", "%%%c format: an integer is required, not %s", t, pyrt_type_name(&v));
        }
        int64_t x = v.a;
        uint64_t u = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        char ds[96];
        int mind = sp.prec > 0 && sp.prec < 90 ? (int)sp.prec : 1;
        int nd = snprintf(ds, sizeof ds, t == 'o' ? "%0*llo" : t == 'x' ? "%0*llx" : "%0*llX", mind, (unsigned long long)u);
        const char *prefix = !sp.alt ? "" : t == 'o' ? "0o" : t == 'x' ? "0x" : "0X";
        pad(&out, &sp, sign_of(x < 0, sp.sign), prefix, ds, (size_t)nd, '>');
        break;
      }
      case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
        double d;
        if (v.tag == PV_FLOAT) d = pv_float(&v);
        else if (is_intlike(&v)) d = (double)v.a;
        else if (np_is_np(&v)) d = np_to_double(&v, "float");
        else pyrt_raise("TypeError", "must be real number, not %s", pyrt_type_name(&v));
        sp.type = t;
        format_float(&out, d, &sp, "float");
        break;
      }
      case 's': case 'r': case 'a': {
        Sb s = {0};
        if (t == 's') pyrt_str_of(&s, &v);
        else pyrt_repr_of(&s, &v);
        Spec s2 = sp;
        s2.sign = 0;
        s2.alt = 0;
        s2.type = 0;
        format_str(&out, s.p ? s.p : "", s.n, &s2);
        free(s.p);
        break;
      }
      case 'c': {
        if (v.tag == PV_STR) {
          const PyStr *s = ptr_of(&v);
          if (utf8_chars(s->s, (size_t)s->len) != 1) pyrt_raise("TypeError", "%%c requires an int or a unicode character, not a string of length %lld", (long long)utf8_chars(s->s, (size_t)s->len));
          Spec s2 = sp;
          s2.sign = 0;
          s2.alt = 0;
          format_str(&out, s->s, (size_t)s->len, &s2);
        } else {
          sp.type = 'c';
          sp.sign = 0;
          sp.alt = 0;
          sp.prec = -1;
          format_int(&out, pyrt_index(&v), &sp, "int");
        }
        break;
      }
      default:
        pyrt_raise("ValueError", "unsupported format character '%c' (0x%x) at index %lld", t, (unsigned)(unsigned char)t,
                   (long long)i);
    }
  }
  if (!map && next < nitems) pyrt_raise("TypeError", "not all arguments converted during string formatting");
  sb_to_str(dst, &out);
}

/* ---- str.format ---- */

static void str_format(PV *dst, const PyStr *f, const Args *a) {
  Sb out = {0};
  int64_t auto_idx = 0;
  int manual = 0, autom = 0;
  for (int64_t i = 0; i < f->len; ++i) {
    char c = f->s[i];
    if (c == '}') {
      if (i + 1 < f->len && f->s[i + 1] == '}') {
        sb_putc(&out, '}');
        ++i;
        continue;
      }
      pyrt_raise("ValueError", "Single '}' encountered in format string");
    }
    if (c != '{') {
      sb_putc(&out, c);
      continue;
    }
    if (i + 1 < f->len && f->s[i + 1] == '{') {
      sb_putc(&out, '{');
      ++i;
      continue;
    }
    int64_t j = i + 1, depth = 1;
    while (j < f->len && depth) {
      if (f->s[j] == '{') ++depth;
      else if (f->s[j] == '}') --depth;
      if (depth) ++j;
    }
    if (j >= f->len) pyrt_raise("ValueError", "Single '{' encountered in format string");
    const char *field = f->s + i + 1;
    size_t flen = (size_t)(j - i - 1);
    size_t nend = 0;
    while (nend < flen && field[nend] != '!' && field[nend] != ':') ++nend;
    const PV *arg = NULL;
    if (nend == 0) {
      if (manual) pyrt_raise("ValueError", "cannot switch from manual field specification to automatic field numbering");
      autom = 1;
      if (auto_idx >= a->npos) pyrt_raise("IndexError", "Replacement index %lld out of range for positional args tuple", (long long)auto_idx);
      arg = &a->pos[auto_idx++];
    } else if (field[0] >= '0' && field[0] <= '9') {
      if (autom) pyrt_raise("ValueError", "cannot switch from automatic field numbering to manual field specification");
      manual = 1;
      int64_t k = 0;
      for (size_t q = 0; q < nend; ++q) {
        if (field[q] < '0' || field[q] > '9') pyrt_raise("RuntimeError", "an attribute or index in a str.format field is not lowered yet");
        k = k * 10 + (field[q] - '0');
      }
      if (k >= a->npos) pyrt_raise("IndexError", "Replacement index %lld out of range for positional args tuple", (long long)k);
      arg = &a->pos[k];
    } else {
      for (long q = 0; q < a->nkw; ++q) {
        const PyStr *kn = ptr_of(&a->kwn->items[q]);
        if ((size_t)kn->len == nend && !memcmp(kn->s, field, nend)) arg = &a->kwv[q];
      }
      if (!arg) pyrt_raise("KeyError", "'%.*s'", (int)nend, field);
    }
    PV v = *arg;
    size_t at = nend;
    if (at < flen && field[at] == '!') {
      if (at + 1 >= flen) pyrt_raise("ValueError", "end of string while looking for conversion specifier");
      char cv = field[at + 1];
      if (cv != 'r' && cv != 's') pyrt_raise("ValueError", "Unknown conversion specifier %c", cv);
      pyrt_convert(&v, &v, cv == 'r' ? 2 : 1);
      at += 2;
    }
    if (at < flen && field[at] == ':') ++at;
    if (memchr(field + at, '{', flen - at)) pyrt_raise("RuntimeError", "a nested replacement field in a format spec is not lowered yet");
    format_value(&out, &v, field + at, flen - at);
    i = j;
  }
  sb_to_str(dst, &out);
}

/* ---- str methods ---- */

static const char *const str_methods[] = {"join", "split", "strip", "lstrip", "rstrip", "upper", "lower", "replace",
                                          "startswith", "endswith", "find", "count", "format"};
enum { NSTR_METHODS = sizeof str_methods / sizeof str_methods[0] };
static const char *const dict_methods[] = {"keys", "values", "items", "get", "pop", "setdefault", "update", "copy",
                                           "clear"};
enum { NDICT_METHODS = sizeof dict_methods / sizeof dict_methods[0] };

static int method_index(const char *const *names, int n, const char *name) {
  for (int k = 0; k < n; ++k) {
    if (!strcmp(names[k], name)) return k;
  }
  return -1;
}

int obj_has_method(const PV *obj, const char *name) {
  if (obj->tag == PV_STR) return method_index(str_methods, NSTR_METHODS, name) >= 0;
  if (obj->tag == PV_DICT) return method_index(dict_methods, NDICT_METHODS, name) >= 0;
  return 0;
}

static const PyStr *str_arg(const PV *v, const char *what) {
  if (v->tag != PV_STR) pyrt_raise("TypeError", "%s", what);
  return ptr_of(v);
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

static void call_str_method(PV *dst, const char *name, const PV *self, const Args *a) {
  const PyStr *s = ptr_of(self);
  int k = method_index(str_methods, NSTR_METHODS, name);
  if (k != 12) no_kwargs(name, a);
  switch (k) {
    case 0: {   /* join */
      if (a->npos != 1) pyrt_raise("TypeError", "str.join() takes exactly one argument (%ld given)", a->npos);
      int64_t n = pyrt_seq_len(&a->pos[0]);
      Sb b = {0};
      for (int64_t i = 0; i < n; ++i) {
        PV x;
        pyrt_seq_item(&a->pos[0], i, &x);
        if (x.tag != PV_STR) {
          pyrt_raise("TypeError", "sequence item %lld: expected str instance, %s found", (long long)i, pyrt_type_name(&x));
        }
        if (i) sb_putn(&b, s->s, (size_t)s->len);
        const PyStr *xs = ptr_of(&x);
        sb_putn(&b, xs->s, (size_t)xs->len);
      }
      sb_to_str(dst, &b);
      return;
    }
    case 1: {   /* split */
      if (a->npos > 2) pyrt_raise("TypeError", "split() takes at most 2 arguments (%ld given)", a->npos);
      const PyStr *sep = (a->npos >= 1 && a->pos[0].tag != PV_NONE) ? str_arg(&a->pos[0], "must be str or None") : NULL;
      int64_t maxsplit = a->npos == 2 ? pyrt_index(&a->pos[1]) : -1;
      if (sep && sep->len == 0) pyrt_raise("ValueError", "empty separator");
      PyList *l = new_list(0);
      PV piece;
      int64_t i = 0, splits = 0;
      if (!sep) {
        while (i < s->len) {
          while (i < s->len && is_space(s->s[i])) ++i;
          if (i >= s->len) break;
          int64_t j = i;
          if (maxsplit >= 0 && splits >= maxsplit) {
            j = s->len;
            while (j > i && is_space(s->s[j - 1])) --j;
          } else {
            while (j < s->len && !is_space(s->s[j])) ++j;
          }
          set_str(&piece, s->s + i, (size_t)(j - i));
          list_append(l, &piece);
          ++splits;
          i = j;
        }
      } else {
        int64_t start = 0;
        for (i = 0; i + sep->len <= s->len;) {
          if ((maxsplit < 0 || splits < maxsplit) && !memcmp(s->s + i, sep->s, (size_t)sep->len)) {
            set_str(&piece, s->s + start, (size_t)(i - start));
            list_append(l, &piece);
            ++splits;
            i += sep->len;
            start = i;
          } else {
            ++i;
          }
        }
        set_str(&piece, s->s + start, (size_t)(s->len - start));
        list_append(l, &piece);
      }
      set_list(dst, l);
      return;
    }
    case 2:
    case 3:
    case 4: {   /* strip, lstrip, rstrip */
      if (a->npos > 1) pyrt_raise("TypeError", "%s expected at most 1 argument, got %ld", name, a->npos);
      const PyStr *cs = (a->npos && a->pos[0].tag != PV_NONE) ? str_arg(&a->pos[0], "strip arg must be None or str") : NULL;
      int64_t lo = 0, hi = s->len;
#define STRIPPED(ch) (cs ? memchr(cs->s, (ch), (size_t)cs->len) != NULL : is_space(ch))
      if (k != 4) while (lo < hi && STRIPPED(s->s[lo])) ++lo;
      if (k != 3) while (hi > lo && STRIPPED(s->s[hi - 1])) --hi;
#undef STRIPPED
      set_str(dst, s->s + lo, (size_t)(hi - lo));
      return;
    }
    case 5:
    case 6: {   /* upper, lower (ASCII) */
      if (a->npos) pyrt_raise("TypeError", "str.%s() takes no arguments (%ld given)", name, a->npos);
      PV r;
      set_str(&r, s->s, (size_t)s->len);
      PyStr *p = ptr_of(&r);
      for (int64_t i = 0; i < p->len; ++i) {
        char c = p->s[i];
        if (k == 5 && c >= 'a' && c <= 'z') p->s[i] = (char)(c - 32);
        if (k == 6 && c >= 'A' && c <= 'Z') p->s[i] = (char)(c + 32);
      }
      *dst = r;
      return;
    }
    case 7: {   /* replace */
      if (a->npos < 2 || a->npos > 3) pyrt_raise("TypeError", "replace expected at least 2 arguments, got %ld", a->npos);
      const PyStr *old = str_arg(&a->pos[0], "replace() argument 1 must be str");
      const PyStr *nw = str_arg(&a->pos[1], "replace() argument 2 must be str");
      int64_t count = a->npos == 3 ? pyrt_index(&a->pos[2]) : -1;
      Sb b = {0};
      int64_t i = 0, done = 0;
      if (old->len == 0) {
        for (; i <= s->len; ++i) {
          if (count < 0 || done < count) {
            sb_putn(&b, nw->s, (size_t)nw->len);
            ++done;
          }
          if (i < s->len) sb_putc(&b, s->s[i]);
        }
      } else {
        while (i < s->len) {
          if ((count < 0 || done < count) && i + old->len <= s->len && !memcmp(s->s + i, old->s, (size_t)old->len)) {
            sb_putn(&b, nw->s, (size_t)nw->len);
            i += old->len;
            ++done;
          } else {
            sb_putc(&b, s->s[i++]);
          }
        }
      }
      sb_to_str(dst, &b);
      return;
    }
    case 8:
    case 9: {   /* startswith, endswith */
      if (a->npos != 1) pyrt_raise("RuntimeError", "%s with start or end is not lowered yet", name);
      const PV *p = &a->pos[0];
      int64_t n = p->tag == PV_TUPLE ? ((const PyTuple *)ptr_of(p))->len : 1;
      int r = 0;
      for (int64_t q = 0; q < n && !r; ++q) {
        const PV *x = p->tag == PV_TUPLE ? &((const PyTuple *)ptr_of(p))->items[q] : p;
        if (x->tag != PV_STR) {
          pyrt_raise("TypeError", "%s first arg must be str or a tuple of str, not %s", name, pyrt_type_name(x));
        }
        const PyStr *t = ptr_of(x);
        if (t->len <= s->len) r = !memcmp(k == 8 ? s->s : s->s + s->len - t->len, t->s, (size_t)t->len);
      }
      set_bool(dst, r);
      return;
    }
    case 10:
    case 11: {   /* find, count (in bytes; ASCII strs agree with Python's character positions) */
      if (a->npos != 1) pyrt_raise("RuntimeError", "%s with start or end is not lowered yet", name);
      const PyStr *t = str_arg(&a->pos[0], "must be str");
      int64_t found = -1, cnt = 0;
      if (t->len == 0) {
        found = 0;
        cnt = utf8_chars(s->s, (size_t)s->len) + 1;
      } else {
        for (int64_t i = 0; i + t->len <= s->len;) {
          if (!memcmp(s->s + i, t->s, (size_t)t->len)) {
            if (found < 0) found = utf8_chars(s->s, (size_t)i);
            ++cnt;
            i += t->len;
          } else {
            ++i;
          }
        }
      }
      set_int(dst, k == 10 ? found : cnt);
      return;
    }
    case 12: str_format(dst, s, a); return;
    default: pyrt_raise("AttributeError", "'str' object has no attribute '%s'", name);
  }
}

static void call_dict_method(PV *dst, const char *name, const PV *self, const Args *a) {
  PyDict *d = ptr_of(self);
  int k = method_index(dict_methods, NDICT_METHODS, name);
  if (k != 6) no_kwargs(name, a);
  switch (k) {
    case 0:
    case 1:
    case 2:
      if (a->npos) pyrt_raise("TypeError", "dict.%s() takes no arguments (%ld given)", name, a->npos);
      set_ptr(dst, PV_DICTVIEW, d);
      dst->b = k;
      return;
    case 3: {   /* get */
      if (a->npos < 1 || a->npos > 2) pyrt_raise("TypeError", "get expected at least 1 argument, got %ld", a->npos);
      PV *v = dict_lookup(d, &a->pos[0]);
      if (v) *dst = *v;
      else if (a->npos == 2) *dst = a->pos[1];
      else set_none(dst);
      return;
    }
    case 4: {   /* pop */
      if (a->npos < 1 || a->npos > 2) pyrt_raise("TypeError", "pop expected at least 1 argument, got %ld", a->npos);
      PV old;
      if (dict_del(d, &a->pos[0], &old)) *dst = old;
      else if (a->npos == 2) *dst = a->pos[1];
      else key_error(&a->pos[0]);
      return;
    }
    case 5: {   /* setdefault */
      if (a->npos < 1 || a->npos > 2) pyrt_raise("TypeError", "setdefault expected at least 1 argument, got %ld", a->npos);
      PV *v = dict_lookup(d, &a->pos[0]);
      if (v) {
        *dst = *v;
        return;
      }
      PV def;
      if (a->npos == 2) def = a->pos[1];
      else set_none(&def);
      dict_set(d, &a->pos[0], &def);
      *dst = def;
      return;
    }
    case 6: {   /* update */
      if (a->npos > 1) pyrt_raise("TypeError", "update expected at most 1 argument, got %ld", a->npos);
      if (a->npos) dict_update(d, &a->pos[0], "update");
      for (long q = 0; q < a->nkw; ++q) dict_set(d, &a->kwn->items[q], &a->kwv[q]);
      set_none(dst);
      return;
    }
    case 7:
      if (a->npos) pyrt_raise("TypeError", "dict.copy() takes no arguments (%ld given)", a->npos);
      set_ptr(dst, PV_DICT, dict_copy(d));
      return;
    case 8:
      if (a->npos) pyrt_raise("TypeError", "dict.clear() takes no arguments (%ld given)", a->npos);
      d->len = 0;
      reindex(d, 8);
      set_none(dst);
      return;
    default: pyrt_raise("AttributeError", "'dict' object has no attribute '%s'", name);
  }
}

void obj_call_method(PV *dst, const char *name, const PV *self, const Args *a) {
  if (self->tag == PV_STR) call_str_method(dst, name, self, a);
  else call_dict_method(dst, name, self, a);
}

/* ---- builtins ---- */

/* Python's `<` for sorting (it raises TypeError as Python's does). */
static int less(const PV *a, const PV *b) {
  PV r;
  pyrt_cmp(0, &r, (PV *)a, (PV *)b);
  return pyrt_truth(&r);
}

static void merge_sort(PV *v, PV *tmp, int64_t n) {
  if (n < 2) return;
  int64_t h = n / 2;
  merge_sort(v, tmp, h);
  merge_sort(v + h, tmp, n - h);
  int64_t i = 0, j = h, k = 0;
  while (i < h && j < n) tmp[k++] = less(&v[j], &v[i]) ? v[j++] : v[i++];
  while (i < h) tmp[k++] = v[i++];
  while (j < n) tmp[k++] = v[j++];
  memcpy(v, tmp, (size_t)n * sizeof(PV));
}

static void reverse_items(PV *v, int64_t n) {
  for (int64_t i = 0; i < n / 2; ++i) {
    PV t = v[i];
    v[i] = v[n - 1 - i];
    v[n - 1 - i] = t;
  }
}

/* list.sort's core: stable, and reverse keeps the stability (as Python's, which reverses, sorts and reverses). */
void obj_sort(PV *items, int64_t n, int reverse) {
  PV *tmp = pyrt_alloc((size_t)(n ? n : 1) * sizeof(PV));
  if (reverse) reverse_items(items, n);
  merge_sort(items, tmp, n);
  if (reverse) reverse_items(items, n);
  free(tmp);
}

static const char *const ext_names[] = {"sorted", "reversed", "any", "all", "dict", "format"};
enum { NEXT_BUILTINS = sizeof ext_names / sizeof ext_names[0] };

int obj_builtin(const char *name) { return method_index(ext_names, NEXT_BUILTINS, name); }
const char *obj_builtin_name(int k) { return ext_names[k]; }

void obj_call_builtin(PV *dst, int k, const Args *a) {
  switch (k) {
    case 0: {   /* sorted */
      static const char *const names[] = {"iterable", "key", "reverse"};
      PV *p[3];
      bind_args("sorted", a, names, 3, 1, p);
      if (p[1] && p[1]->tag != PV_NONE) pyrt_raise("RuntimeError", "sorted() with a key function is not lowered yet");
      int64_t n = pyrt_seq_len(p[0]);
      PyList *l = new_list(n);
      for (int64_t i = 0; i < n; ++i) pyrt_seq_item(p[0], i, &l->items[i]);
      obj_sort(l->items, n, p[2] ? pyrt_truth(p[2]) : 0);
      set_list(dst, l);
      return;
    }
    case 1: {   /* reversed: made at once, as a list */
      no_kwargs("reversed", a);
      if (a->npos != 1) pyrt_raise("TypeError", "reversed expected 1 argument, got %ld", a->npos);
      if (a->pos[0].tag == PV_DICT) pyrt_raise("RuntimeError", "reversed() of a dict is not lowered yet");
      int64_t n = pyrt_seq_len(&a->pos[0]);
      PyList *l = new_list(n);
      for (int64_t i = 0; i < n; ++i) pyrt_seq_item(&a->pos[0], n - 1 - i, &l->items[i]);
      set_list(dst, l);
      return;
    }
    case 2:
    case 3: {   /* any, all */
      no_kwargs(k == 2 ? "any" : "all", a);
      if (a->npos != 1) pyrt_raise("TypeError", "%s() takes exactly one argument (%ld given)", k == 2 ? "any" : "all", a->npos);
      int64_t n = pyrt_seq_len(&a->pos[0]);
      int r = k == 3;
      for (int64_t i = 0; i < n; ++i) {
        PV x;
        pyrt_seq_item(&a->pos[0], i, &x);
        if (pyrt_truth(&x) == (k == 2)) {
          r = k == 2;
          break;
        }
      }
      set_bool(dst, r);
      return;
    }
    case 4: {   /* dict */
      if (a->npos > 1) pyrt_raise("TypeError", "dict expected at most 1 argument, got %ld", a->npos);
      PyDict *d = new_dict();
      if (a->npos) dict_update(d, &a->pos[0], "dict");
      for (long q = 0; q < a->nkw; ++q) dict_set(d, &a->kwn->items[q], &a->kwv[q]);
      set_ptr(dst, PV_DICT, d);
      return;
    }
    case 5: {   /* format */
      static const char *const names[] = {"value", "format_spec"};
      PV *p[2];
      bind_args("format", a, names, 2, 1, p);
      Sb b = {0};
      if (p[1]) {
        if (p[1]->tag != PV_STR) pyrt_raise("TypeError", "format() argument 2 must be str, not %s", pyrt_type_name(p[1]));
        const PyStr *s = ptr_of(p[1]);
        format_value(&b, p[0], s->s, (size_t)s->len);
      } else {
        format_value(&b, p[0], "", 0);
      }
      sb_to_str(dst, &b);
      return;
    }
    default: pyrt_raise("SystemError", "unknown builtin");
  }
}

/* ---- a call of a def: defaults ---- */

/* Fills the parameters a call left out (spec: "fname|argcount|kwonly|given flags|names") from the def's defaults tuple
 * (the last ones of its positional parameters) and kwdefaults dict, or raises CPython's TypeError for the missing ones. */
void pyrt_fill_args(PV *argv, const char *spec, PV *defaults, PV *kwdefaults) {
  char fname[256], names[4096], given[256];
  int argc = 0, kwonly = 0;
  if (sscanf(spec, "%255[^|]|%d|%d|%255[^|]|%4095s", fname, &argc, &kwonly, given, names) != 5) {
    pyrt_raise("RuntimeError", "bad argument spec");
  }
  const char *name[256];
  int nn = 0;
  for (char *s = names, *t; nn < 256 && (t = strtok(s, ",")); s = NULL) name[nn++] = t;
  int64_t nd = defaults->tag == PV_UNBOUND ? 0 : pyrt_seq_len(defaults);
  const PyDict *kwd = kwdefaults->tag == PV_DICT ? ptr_of(kwdefaults) : NULL;
  int miss[256], nmiss = 0, kwmiss = 0;
  for (int i = 0; i < argc + kwonly; ++i) {
    if (given[i] == '1') continue;
    if (i < argc) {
      int64_t j = i - (argc - nd);
      if (j >= 0) {
        pyrt_seq_item(defaults, j, &argv[i]);
        continue;
      }
    } else if (kwd) {
      PV key;
      set_str(&key, name[i], strlen(name[i]));
      const PV *v = dict_lookup(kwd, &key);
      if (v) {
        argv[i] = *v;
        continue;
      }
    }
    if (i >= argc && nmiss && !kwmiss) continue;   /* positional ones are reported first */
    if (i >= argc && !kwmiss) kwmiss = 1;
    miss[nmiss++] = i;
  }
  if (!nmiss) return;
  Sb b = {0};
  for (int q = 0; q < nmiss; ++q) {
    if (q) sb_puts(&b, nmiss == 2 ? " and " : q == nmiss - 1 ? ", and " : ", ");
    sb_printf(&b, "'%s'", name[miss[q]]);
  }
  pyrt_raise("TypeError", "%s() missing %d required %s argument%s: %s", fname, nmiss,
             kwmiss ? "keyword-only" : "positional", nmiss == 1 ? "" : "s", b.p);
}
