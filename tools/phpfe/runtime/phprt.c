/* The runtime of the PHP front end (phprt.h, docs/notes/php-pathb.md). The semantics follow PHP 8.3 (Zend/zend_operators.c,
 * ext/standard): loose comparison and numeric strings, integer overflow to float, the float formats of echo (precision 14)
 * and var_dump (serialize_precision -1), copy-on-write arrays with insertion order. A runtime error prints the first
 * line PHP's CLI prints (with display_errors off) to stderr, without the file and line, and exits with status 255.
 * Warnings go to stderr too and the program goes on, as in PHP. */
#define _GNU_SOURCE
#include "phprt_int.h"

#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- errors */

void fatalf(const char *kind, const char *fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  phprt_throw_new(kind, buf);
}

int phprt_silence;

int phprt_silence_begin(void) { return phprt_silence++; }
void phprt_silence_end(int saved) { phprt_silence = saved; }

/* A warning, notice or deprecation: the user's error handler first (even under @, as php), then stderr. */
static void report(int level, const char *kind, const char *fmt, va_list ap) {
  char buf[2048];
  vsnprintf(buf, sizeof buf, fmt, ap);
  if (!phprt_user_error(level, buf) || phprt_silence) return;
  fflush(stdout);
  fprintf(stderr, "PHP %s:  %s\n", kind, buf);
}

void warnf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  report(2, "Warning", fmt, ap);
  va_end(ap);
}

void noticef(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  report(8, "Notice", fmt, ap);
  va_end(ap);
}

void deprecatedf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  report(8192, "Deprecated", fmt, ap);
  va_end(ap);
}

void *xalloc(size_t n) {
  void *p = n > (size_t)PTRDIFF_MAX ? NULL : malloc(n ? n : 1);
  if (!p) {
    fputs("PHP Fatal error:  Out of memory\n", stderr);
    exit(255);
  }
  return p;
}

const char *type_name(const PV *v) {
  v = deref(v);
  switch (v->tag) {
    case PHP_UNDEF:
    case PHP_NULL: return "null";
    case PHP_FALSE:
    case PHP_TRUE: return "bool";
    case PHP_LONG: return "int";
    case PHP_DOUBLE: return "float";
    case PHP_STRING: return "string";
    case PHP_ARRAY: return "array";
    case PHP_OBJECT: return obj(v)->cls->name->s;
    case PHP_RESOURCE: return "resource";
    default: return "unknown";
  }
}

/* ---------------------------------------------------------------- values */

const PV phprt_null_value = {PHP_NULL, 0, 0};

PStr *new_str(const char *s, int64_t len) {
  PStr *p = xalloc(sizeof(PStr) + (size_t)len + 1);
  p->s = (char *)(p + 1);
  p->buf = NULL;
  p->shared = 0;
  p->len = len;
  if (len) memcpy(p->s, s, (size_t)len);
  p->s[len] = 0;
  return p;
}
PStr *cstr(const char *s) { return new_str(s, (int64_t)strlen(s)); }

PStr *lower_str(const char *s, int64_t len) {
  PStr *p = new_str(s, len);
  for (int64_t i = 0; i < len; i++)
    if (p->s[i] >= 'A' && p->s[i] <= 'Z') p->s[i] = (char)(p->s[i] + 32);
  return p;
}

void phprt_set_null(PV *dst) { set_null(W(dst)); }
void phprt_set_bool(PV *dst, int b) { set_bool(W(dst), b); }
void phprt_set_long(PV *dst, int64_t v) { set_long(W(dst), v); }
void phprt_set_double_bits(PV *dst, int64_t bits) { dst = W(dst); dst->tag = PHP_DOUBLE; dst->pad = 0; dst->v = bits; }
void phprt_unset_var(PV *dst) { phprt_release(dst); }

void phprt_str(PV *dst, const char *bytes, int64_t len) { set_pstr(W(dst), new_str(bytes, len)); }

void phprt_frame_init(PV *frame, int n) { memset(frame, 0, sizeof(PV) * (size_t)n); }

PV pv_copy(const PV *v) {
  PV t = *deref(v);
  if (t.tag == PHP_ARRAY) arr(&t)->rc++;
  else if (t.tag == PHP_STRING) str(&t)->shared = 1;
  return t;
}

void phprt_assign(PV *dst, const PV *src) {
  PV t = pv_copy(src);
  *W(dst) = t;
}

void phprt_copy(PV *dst, const PV *src) { *dst = pv_copy(src); }

/* A temporary used once: its value moves to DST, and the temporary is left undefined (nothing to release). A reference
 * is copied: the value it names is what a parameter takes. */
void phprt_move(PV *dst, PV *src) {
  if (src->tag == PHP_REFERENCE) {
    phprt_copy(dst, src);
    return;
  }
  *dst = *src;
  src->tag = PHP_UNDEF;
}

/* ---------------------------------------------------------------- arrays */

static uint64_t hash_key(const PV *k) {
  if (k->tag == PHP_LONG) return (uint64_t)k->v * 0x9E3779B97F4A7C15ull;
  PStr *s = str(k);
  uint64_t h = 1469598103934665603ull;
  for (int64_t i = 0; i < s->len; i++) h = (h ^ (unsigned char)s->s[i]) * 1099511628211ull;
  return h ^ 0x5bd1e995ull;
}

static int key_eq(const PV *a, const PV *b) {
  if (a->tag != b->tag) return 0;
  if (a->tag == PHP_LONG) return a->v == b->v;
  return str(a)->len == str(b)->len && memcmp(str(a)->s, str(b)->s, (size_t)str(a)->len) == 0;
}

PArr *new_arr(int64_t cap) {
  PArr *a = xalloc(sizeof *a);
  if (cap < 4) cap = 4;
  a->rc = 1;
  a->n = 0;
  a->cap = cap;
  a->keys = xalloc(sizeof(PV) * (size_t)cap);
  a->vals = xalloc(sizeof(PV) * (size_t)cap);
  a->next = INT64_MIN;
  a->ipos = 0;
  a->hcap = 0;
  a->hash = NULL;
  a->packed = 1;
  return a;
}

/* The hash of the entries, sized for the capacity. */
static void build_hash(PArr *a) {
  int64_t hcap = 8;
  while (hcap < 2 * a->cap) hcap *= 2;
  if (hcap != a->hcap || !a->hash) {
    free(a->hash);
    a->hcap = hcap;
    a->hash = xalloc(sizeof(int64_t) * (size_t)hcap);
  }
  for (int64_t i = 0; i < a->hcap; i++) a->hash[i] = -1;
  uint64_t m = (uint64_t)a->hcap - 1;
  for (int64_t e = 0; e < a->n; e++) {
    uint64_t h = hash_key(&a->keys[e]) & m;
    while (a->hash[h] >= 0) h = (h + 1) & m;
    a->hash[h] = e;
  }
}

/* After the keys changed: packed again, or the hash rebuilt. */
static void rehash(PArr *a) {
  a->packed = 1;
  for (int64_t e = 0; e < a->n; e++)
    if (a->keys[e].tag != PHP_LONG || a->keys[e].v != e) {
      a->packed = 0;
      break;
    }
  if (!a->packed) build_hash(a);
}

int64_t arr_find(const PArr *a, const PV *k) {
  if (a->packed) return k->tag == PHP_LONG && (uint64_t)k->v < (uint64_t)a->n ? k->v : -1;
  uint64_t m = (uint64_t)a->hcap - 1, h = hash_key(k) & m;
  while (a->hash[h] >= 0) {
    if (key_eq(&a->keys[a->hash[h]], k)) return a->hash[h];
    h = (h + 1) & m;
  }
  return -1;
}

/* A new entry KEY (not present) with a null value; its index. */
int64_t arr_insert(PArr *a, const PV *k) {
  int grown = 0;
  if (a->n == a->cap) {
    a->cap *= 2;
    a->keys = realloc(a->keys, sizeof(PV) * (size_t)a->cap);
    a->vals = realloc(a->vals, sizeof(PV) * (size_t)a->cap);
    if (!a->keys || !a->vals) xalloc((size_t)-1);
    grown = 1;
  }
  int64_t e = a->n++;
  a->keys[e] = *k;
  set_null(&a->vals[e]);
  if (a->packed) {
    if (!(k->tag == PHP_LONG && k->v == e)) {
      a->packed = 0;
      build_hash(a);
    }
  } else if (grown) {
    build_hash(a);
  } else {
    uint64_t m = (uint64_t)a->hcap - 1, h = hash_key(k) & m;
    while (a->hash[h] >= 0) h = (h + 1) & m;
    a->hash[h] = e;
  }
  if (k->tag == PHP_LONG && (a->next == INT64_MIN || k->v >= a->next))
    a->next = k->v < INT64_MAX ? k->v + 1 : INT64_MAX;
  return e;
}

void arr_remove(PArr *a, int64_t e) {
  int last = e == a->n - 1;
  if (!a->packed) {
    /* take E out of the hash (backward-shift deletion), then renumber the entries after it */
    uint64_t m = (uint64_t)a->hcap - 1, h = hash_key(&a->keys[e]) & m;
    while (a->hash[h] != e) h = (h + 1) & m;
    for (uint64_t j = h;;) {
      j = (j + 1) & m;
      if (a->hash[j] < 0) break;
      uint64_t ideal = hash_key(&a->keys[a->hash[j]]) & m;
      /* the entry at J may move to H unless its ideal slot lies cyclically in (H, J] */
      if ((j > h && (ideal <= h || ideal > j)) || (j < h && ideal <= h && ideal > j)) {
        a->hash[h] = a->hash[j];
        h = j;
      }
    }
    a->hash[h] = -1;
    if (!last)
      for (int64_t i = 0; i < a->hcap; i++)
        if (a->hash[i] > e) a->hash[i]--;
  }
  memmove(&a->keys[e], &a->keys[e + 1], sizeof(PV) * (size_t)(a->n - e - 1));
  memmove(&a->vals[e], &a->vals[e + 1], sizeof(PV) * (size_t)(a->n - e - 1));
  a->n--;
  if (a->packed && !last) rehash(a);  /* the keys after E no longer match their places */
}

/* The value slot of KEY, created (null) when missing. */
PV *arr_lookup_w(PArr *a, const PV *k) {
  int64_t e = arr_find(a, k);
  if (e < 0) e = arr_insert(a, k);
  return &a->vals[e];
}

PV *arr_append(PArr *a) {
  PV k = {0};
  if (a->next == INT64_MAX) phprt_fatal("Error", "Cannot add element to the array as the next element is already occupied");
  set_long(&k, a->next == INT64_MIN ? 0 : a->next);
  int64_t e = arr_insert(a, &k); /* before reading a->vals: the insert may move it */
  return &a->vals[e];
}

/* An element copied into the new element D, the way php copies array elements (zend_array_dup, array_values,
 * array_merge, ...): a reference with other holders stays one, a lone one is copied as its value. */
static void elem_copy(PV *d, const PV *x) {
  if (x->tag == PHP_REFERENCE && ref_of(x)->rc > 1) {
    if (d->tag == PHP_REFERENCE || d->tag == PHP_ARRAY) phprt_release(d);
    ref_of(x)->rc++;
    *d = *x;
  } else {
    phprt_assign(d, deref(x));
  }
}

PArr *arr_copy(const PArr *s) {
  PArr *a = new_arr(s->n);
  for (int64_t e = 0; e < s->n; e++) {
    PV *v = arr_lookup_w(a, &s->keys[e]);
    elem_copy(v, &s->vals[e]);
  }
  a->next = s->next;
  a->ipos = s->ipos;
  return a;
}

int64_t arr_find_cstr(const PArr *a, const char *s) {
  PV k = {0};
  PStr *t = cstr(s);
  set_pstr(&k, t);
  int64_t e = arr_find(a, &k);
  free(t);
  return e;
}

PV *arr_set_cstr(PArr *a, const char *s) {
  PV k = {0};
  set_pstr(&k, cstr(s));
  return arr_lookup_w(a, &k);
}

/* PHP's key of a value used as an array offset (zend_hash.c, the "numeric string" rule of ZEND_HANDLE_NUMERIC_STR). */
static int canonical_long(const char *s, int64_t len, int64_t *out) {
  int64_t i = 0;
  if (len == 0 || len > 20) return 0;
  if (s[0] == '-') {
    i = 1;
    if (len == 1) return 0;
  }
  if (s[i] == '0' && len - i > 1) return 0;
  if (s[i] == '0' && i == 1) return 0; /* "-0" is a string key */
  for (int64_t j = i; j < len; j++)
    if (s[j] < '0' || s[j] > '9') return 0;
  errno = 0;
  char *end;
  long long v = strtoll(s, &end, 10);
  if (errno || end != s + len) return 0;
  *out = v;
  return 1;
}

PV norm_key(const PV *k0) {
  const PV *k = deref(k0);
  PV r = {0};
  switch (k->tag) {
    case PHP_LONG: return *k;
    case PHP_STRING: {
      int64_t l;
      if (canonical_long(str(k)->s, str(k)->len, &l)) {
        set_long(&r, l);
        return r;
      }
      return *k;
    }
    case PHP_DOUBLE: {
      double d = dbl(k);
      if (!isfinite(d)) set_long(&r, 0);
      else set_long(&r, (int64_t)d);
      return r;
    }
    case PHP_TRUE: set_long(&r, 1); return r;
    case PHP_FALSE: set_long(&r, 0); return r;
    case PHP_NULL: set_pstr(&r, new_str("", 0)); return r;
    case PHP_ARRAY: phprt_fatal("TypeError", "Illegal offset type");
    default: fatalf("TypeError", "Cannot access offset of type %s on array", type_name(k));
  }
}

void phprt_new_array(PV *dst) { set_parr(dst, new_arr(4)); }

void phprt_array_add(PV *a, const PV *key, const PV *val) {
  PV *slot;
  a = W(a);
  if (key) {
    PV k = norm_key(key);
    slot = arr_lookup_w(arr(a), &k);
  } else {
    slot = arr_append(arr(a));
  }
  phprt_assign(slot, val);
}

/* [..., &$x]: the element is the reference REF holds. */
void phprt_array_add_ref(PV *a, const PV *key, PV *ref) {
  PV *slot;
  a = W(a);
  if (key) {
    PV k = norm_key(key);
    slot = arr_lookup_w(arr(a), &k);
  } else {
    slot = arr_append(arr(a));
  }
  phprt_assign_ref(slot, ref);
}

/* [...$x]: the elements of the array (or Traversable) SRC; integer keys are renumbered, string keys kept. */
void phprt_array_spread(PV *a, const PV *src) {
  src = deref(src);
  a = W(a);
  if (src->tag == PHP_OBJECT) {
    PV it = {0}, pos = {0}, k = {0}, v = {0};
    memset(&it, 0, sizeof it);
    memset(&pos, 0, sizeof pos);
    memset(&k, 0, sizeof k);
    memset(&v, 0, sizeof v);
    phprt_fe_reset(&it, &pos, src);
    while (phprt_fe_fetch(&it, &pos, &k, &v)) {
      if (deref(&k)->tag == PHP_STRING) phprt_assign(arr_lookup_w(arr(a), deref(&k)), &v);
      else phprt_assign(arr_append(arr(a)), &v);
    }
    phprt_unset_var(&k);
    phprt_unset_var(&v);
    phprt_unset_var(&it);
    return;
  }
  if (src->tag != PHP_ARRAY) fatalf("Error", "Only arrays and Traversables can be unpacked");
  PArr *s = arr(src);
  s->rc++;
  for (int64_t e = 0; e < s->n; e++) {
    if (s->vals[e].tag == PHP_UNDEF) continue;
    /* a reference with other holders stays one (ZEND_ADD_ARRAY_UNPACK): f(...[&$x]) passes $x to a by-reference
     * parameter */
    elem_copy(s->keys[e].tag == PHP_STRING ? arr_lookup_w(arr(a), &s->keys[e]) : arr_append(arr(a)), &s->vals[e]);
  }
  s->rc--;
}

/* The array of CONTAINER, made writable (copied when shared). */
PArr *separate(PV *c) {
  PArr *a = arr(c);
  if (a->rc > 1) {
    a->rc--;
    a = arr_copy(a);
    set_parr(c, a);
  }
  return a;
}

void phprt_dim_assign(PV *c, const PV *key, const PV *v) {
  PV *x = W(c);
  if (x->tag == PHP_OBJECT) {
    PV args[2];
    if (key) args[0] = *key;
    else set_null(&args[0]);
    args[1] = *v;
    if (array_access(obj(x), "offsetSet", NULL, args, 2)) return;
  }
  if (x->tag == PHP_STRING) {
    /* $s[i] = 'c': the byte at I (the string padded with spaces up to it) */
    if (!key) phprt_fatal("Error", "[] operator not supported for strings");
    const PV *k = deref(key);
    int64_t i;
    if (k->tag == PHP_LONG) i = k->v;
    else if (k->tag == PHP_STRING && canonical_long(str(k)->s, str(k)->len, &i)) {
    } else if (k->tag == PHP_DOUBLE) i = (int64_t)dbl(k);
    else if (k->tag == PHP_TRUE || k->tag == PHP_FALSE) i = k->tag == PHP_TRUE;
    else {
      fatalf("TypeError", "Cannot access offset of type %s on string", type_name(k));
      return;
    }
    PStr *s = str(x);
    if (i < 0) i += s->len;
    if (i < 0) {
      warnf("Illegal string offset " "%lld", (long long)(i - s->len));
      return;
    }
    PStr *cv = to_str(deref(v));
    if (cv->len == 0) phprt_fatal("Error", "Cannot assign an empty string to a string offset");
    if (cv->len > 1) warnf("Only the first byte will be assigned to the string offset");
    int64_t len = i >= s->len ? i + 1 : s->len;
    char *buf = xalloc((size_t)len);
    memcpy(buf, s->s, (size_t)s->len);
    if (len > s->len) memset(buf + s->len, ' ', (size_t)(len - s->len));
    PStr *o = new_str(buf, len);
    free(buf);
    o->s[i] = cv->s[0];
    set_pstr(x, o);
    return;
  }
  phprt_assign(phprt_dim_w(c, key), v);
}

PV *phprt_dim_w(PV *c, const PV *key) {
  c = W(c);
  if (c->tag == PHP_OBJECT) {
    /* $obj[k][...] = ...: the write reaches a copy of offsetGet's value (php's "Indirect modification") */
    PV *r = xalloc(sizeof *r);
    memset(r, 0, sizeof *r);
    if (array_access(obj(c), "offsetGet", r, key ? key : &(PV){0}, 1)) return r;
  }
  if (c->tag == PHP_OBJECT) fatalf("Error", "Cannot use object of type %s as array", obj(c)->cls->name->s);
  if (c->tag == PHP_UNDEF || c->tag == PHP_NULL || c->tag == PHP_FALSE) {
    if (c->tag == PHP_FALSE) deprecatedf("Automatic conversion of false to array is deprecated");
    phprt_new_array(c);
  }
  if (c->tag == PHP_STRING) phprt_fatal("Error", "string offsets are not supported by the PHP front end");
  if (c->tag != PHP_ARRAY) phprt_fatal("Error", "Cannot use a scalar value as an array");
  PArr *a = separate(c);
  if (!key) return arr_append(a);
  PV k = norm_key(key);
  return arr_lookup_w(a, &k);
}

static void key_text(const PV *k, char *buf, size_t n) {
  if (k->tag == PHP_LONG) snprintf(buf, n, "%lld", (long long)k->v);
  else snprintf(buf, n, "\"%s\"", str(k)->s);
}

static void str_offset(PV *dst, const PStr *s, const PV *key, int quiet) {
  const PV *k = deref(key);
  int64_t i;
  if (k->tag == PHP_LONG) i = k->v;
  else if (k->tag == PHP_STRING && canonical_long(str(k)->s, str(k)->len, &i)) {
  } else if (k->tag == PHP_DOUBLE) i = (int64_t)dbl(k);
  else if (k->tag == PHP_TRUE || k->tag == PHP_FALSE) i = k->tag == PHP_TRUE;
  else {
    if (quiet) { set_null(dst); return; }
    phprt_fatal("TypeError", "Cannot access offset of type string on string");
    return;
  }
  if (i < 0) i += s->len;
  if (i < 0 || i >= s->len) {
    if (quiet) { set_null(dst); return; }
    warnf("Uninitialized string offset %lld", (long long)(k->tag == PHP_LONG ? k->v : i));
    set_pstr(dst, new_str("", 0));
    return;
  }
  set_pstr(dst, new_str(&s->s[i], 1));
}

void phprt_dim_r(PV *dst, const PV *c0, const PV *key, int quiet) {
  const PV *c = deref(c0);
  if (c->tag == PHP_ARRAY) {
    PV k = norm_key(key);
    int64_t e = arr_find(arr(c), &k);
    if (e < 0) {
      if (!quiet) {
        char buf[300];
        key_text(&k, buf, sizeof buf);
        warnf("Undefined array key %s", buf);
      }
      set_null(dst);
      return;
    }
    phprt_assign(dst, &arr(c)->vals[e]);
    return;
  }
  if (c->tag == PHP_STRING) {
    str_offset(dst, str(c), key, quiet);
    return;
  }
  if (c->tag == PHP_OBJECT) {
    PV r = {0};
    /* ?? asks offsetExists first */
    if (quiet && array_access(obj(c), "offsetExists", &r, key, 1) && !phprt_truthy(&r)) {
      set_null(dst);
      return;
    }
    if (array_access(obj(c), "offsetGet", &r, key, 1)) {
      *W(dst) = r;
      return;
    }
    if (quiet) { set_null(dst); return; }
    fatalf("Error", "Cannot use object of type %s as array", obj(c)->cls->name->s);
  }
  if (!quiet) warnf("Trying to access array offset on value of type %s", type_name(c));
  set_null(dst);
}

int phprt_isset_dim(const PV *c0, const PV *key) {
  const PV *c = deref(c0);
  PV t = {0};
  if (c->tag == PHP_OBJECT) {
    PV r = {0};
    return array_access(obj(c), "offsetExists", &r, key, 1) && phprt_truthy(&r);
  }
  if (c->tag != PHP_ARRAY && c->tag != PHP_STRING) return 0;
  if (deref(key)->tag == PHP_ARRAY) return 0;
  phprt_dim_r(&t, c, key, 1);
  return phprt_isset(&t);
}

PV *phprt_dim_u(PV *c, const PV *key) {
  PV *w = W(c);
  if (w->tag == PHP_OBJECT) return phprt_dim_w(c, key);
  if (w->tag == PHP_ARRAY) {
    PV k = norm_key(key);
    if (arr_find(arr(w), &k) >= 0) return phprt_dim_w(c, key);
  }
  if (w->tag == PHP_STRING) phprt_fatal("Error", "Cannot unset string offsets");
  PV *r = xalloc(sizeof *r);
  memset(r, 0, sizeof *r);
  set_null(r);
  return r;
}

void phprt_unset_dim(PV *c, const PV *key) {
  c = W(c);
  if (c->tag == PHP_OBJECT && array_access(obj(c), "offsetUnset", NULL, key, 1)) return;
  if (c->tag == PHP_OBJECT) fatalf("Error", "Cannot use object of type %s as array", obj(c)->cls->name->s);
  if (c->tag != PHP_ARRAY) return;
  PV k = norm_key(key);
  PArr *a = arr(c);
  if (arr_find(a, &k) < 0) return;
  a = separate(c);
  int64_t e = arr_find(a, &k);
  phprt_release(&a->vals[e]);
  arr_remove(a, e);
}

void phprt_fe_reset(PV *iter, PV *pos, const PV *subject) {
  const PV *s = deref(subject);
  if (s->tag == PHP_OBJECT) {
    PObj *o = obj(s);
    PClass *agg = find_class("IteratorAggregate", 17), *it = find_class("Iterator", 8);
    while (instance_of_class(o->cls, agg)) {
      PV r = {0};
      PCall c;
      phprt_resolve_method(&c, s, "getIterator", NULL);
      phprt_call(&c, &r, NULL, 0);
      const PV *x = deref(&r);
      if (x->tag != PHP_OBJECT || !instance_of_class(obj(x)->cls, find_class("Traversable", 11)))
        fatalf("TypeError", "%s::getIterator(): Return value must be of type Traversable, %s returned", o->cls->name->s,
               type_name(x));
      o = obj(x);
    }
    if (instance_of_class(o->cls, it)) {
      if (!strcmp(o->cls->name->s, "Generator")) phprt_gen_traverse(o);
      set_pobj(iter, o);
      set_long(pos, 0);
      return;
    }
    set_parr(iter, obj_props_array(o, phprt_scope, 0));
    set_long(pos, 0);
    return;
  }
  if (s->tag != PHP_ARRAY) {
    warnf("foreach() argument must be of type array|object, %s given", type_name(s));
    phprt_new_array(iter);
  } else {
    phprt_assign(iter, s);
  }
  set_long(pos, 0);
}

void phprt_fe_reset_ref(PV *iter, PV *pos, PV *subject) {
  PV *s = W(subject);
  if (s->tag == PHP_UNDEF || s->tag == PHP_NULL || s->tag != PHP_ARRAY) {
    if (s->tag == PHP_OBJECT) fatalf("Error", "foreach by reference over an object is not supported by the PHP front end");
    warnf("foreach() argument must be of type array|object, %s given", type_name(s));
    set_ptr(iter, NULL);
  } else {
    separate(s);
    set_ptr(iter, s);
  }
  set_long(pos, 0);
}

int phprt_fe_fetch_ref(PV *iter, PV *pos, PV *key, PV *val) {
  PV *s = ptr_of(iter);
  if (!s || s->tag != PHP_ARRAY) return 0;
  PArr *a = separate(s);
  /* unset() in the body takes entries out (the later ones move down): the place after the element VAL is bound to,
   * found again; that element itself unset, the one that moved into its place */
  if (pos->v > 0 && (pos->v > a->n || a->vals[pos->v - 1].tag != PHP_REFERENCE || val->tag != PHP_REFERENCE ||
                     ref_of(&a->vals[pos->v - 1]) != ref_of(val))) {
    int64_t i = (pos->v < a->n ? pos->v : a->n) - 1;
    while (i >= 0 && !(val->tag == PHP_REFERENCE && a->vals[i].tag == PHP_REFERENCE && ref_of(&a->vals[i]) == ref_of(val))) i--;
    pos->v = i >= 0 ? i + 1 : pos->v - 1;
  }
  if (pos->v >= a->n) return 0;
  phprt_assign_ref(val, &a->vals[pos->v]);
  if (key) phprt_assign(key, &a->keys[pos->v]);
  pos->v++;
  return 1;
}

static void iter_call(PV *it, const char *m, PV *ret) {
  PCall c;
  phprt_resolve_method(&c, it, m, NULL);
  phprt_call(&c, ret, NULL, 0);
}

int phprt_fe_fetch(PV *iter, PV *pos, PV *key, PV *val) {
  if (iter->tag == PHP_OBJECT) {
    PV r = {0};
    iter_call(iter, pos->v == 0 ? "rewind" : "next", &r);
    pos->v = 1;
    iter_call(iter, "valid", &r);
    if (!phprt_truthy(&r)) return 0;
    iter_call(iter, "current", &r);
    phprt_assign(val, &r);
    if (key) {
      iter_call(iter, "key", &r);
      phprt_assign(key, &r);
    }
    return 1;
  }
  PArr *a = arr(iter);
  if (pos->v >= a->n) return 0;
  phprt_assign(val, &a->vals[pos->v]);
  if (key) phprt_assign(key, &a->keys[pos->v]);
  pos->v++;
  return 1;
}

/* ---------------------------------------------------------------- numbers and strings */

/* The significant digits of |d| (no trailing zeros) and the position of the decimal point (d = 0.DIGITS * 10^decpt):
 * PREC digits correctly rounded (zend_dtoa mode 2), or with PREC 0 the shortest digits that read back as d (mode 0). */
static void dtoa_digits(double d, int prec, char *digits, int *decpt) {
  char buf[64];
  d = fabs(d);
  if (d == 0) {
    strcpy(digits, "0");
    *decpt = 1;
    return;
  }
  if (prec == 0) {
    for (int p = 1; p <= 17; p++) {
      snprintf(buf, sizeof buf, "%.*e", p - 1, d);
      if (strtod(buf, NULL) == d) break;
    }
  } else {
    snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
  }
  char *e = strchr(buf, 'e');
  int n = 0;
  for (char *p = buf; p < e; p++)
    if (*p != '.') digits[n++] = *p;
  while (n > 1 && digits[n - 1] == '0') n--;
  digits[n] = 0;
  *decpt = atoi(e + 1) + 1;
}

/* zend_gcvt: the format of echo (ndigit 14, mode 2) and of var_dump (ndigit 17, mode 0). */
void fmt_double(double d, int ndigit, int mode0, char *out) {
  if (isnan(d)) { strcpy(out, "NAN"); return; }
  if (isinf(d)) { strcpy(out, d < 0 ? "-INF" : "INF"); return; }
  char digits[54];
  int decpt;
  dtoa_digits(d, mode0 ? 0 : ndigit, digits, &decpt);
  char *o = out;
  if (signbit(d)) *o++ = '-';
  if (decpt < 0 ? decpt < -3 : decpt > ndigit) {
    int e = decpt - 1;
    *o++ = digits[0];
    *o++ = '.';
    if (digits[1] == 0) *o++ = '0';
    else for (char *p = digits + 1; *p; p++) *o++ = *p;
    o += sprintf(o, "E%c%d", e < 0 ? '-' : '+', e < 0 ? -e : e);
  } else if (decpt <= 0) {
    *o++ = '0';
    *o++ = '.';
    for (int i = decpt; i < 0; i++) *o++ = '0';
    for (char *p = digits; *p; p++) *o++ = *p;
    *o = 0;
  } else {
    int n = (int)strlen(digits), i;
    for (i = 0; i < decpt; i++) *o++ = i < n ? digits[i] : '0';
    if (n > decpt) {
      *o++ = '.';
      for (; i < n; i++) *o++ = digits[i];
    }
    *o = 0;
  }
}

PStr *to_str(const PV *v0) {
  const PV *v = deref(v0);
  char buf[64];
  switch (v->tag) {
    case PHP_STRING: return str(v);
    case PHP_NULL:
    case PHP_FALSE: return new_str("", 0);
    case PHP_TRUE: return new_str("1", 1);
    case PHP_LONG: snprintf(buf, sizeof buf, "%lld", (long long)v->v); return cstr(buf);
    case PHP_DOUBLE: fmt_double(dbl(v), 14, 0, buf); return cstr(buf);
    case PHP_ARRAY: warnf("Array to string conversion"); return cstr("Array");
    case PHP_OBJECT: return obj_to_str(obj(v));
    case PHP_RESOURCE: snprintf(buf, sizeof buf, "Resource id #%lld", (long long)res_of(v)->id); return cstr(buf);
    default: phprt_fatal("Error", "unknown value");
  }
}

/* is_numeric_string_ex: 2 when S is an integer string (in *l), 1 a float string (in *d), 0 not numeric. Leading and
 * trailing whitespace are allowed. With TRAILING set, *trailing reports a numeric prefix followed by other bytes (the
 * value of the prefix is returned). */
int numeric_str(const char *s, int64_t len, int64_t *l, double *d, int *trailing) {
  const char *p = s, *end = s + len;
  if (trailing) *trailing = 0;
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\v' || *p == '\f')) p++;
  const char *start = p;
  if (p < end && (*p == '-' || *p == '+')) p++;
  const char *digits = p;
  while (p < end && *p >= '0' && *p <= '9') p++;
  int int_digits = (int)(p - digits);
  int is_float = 0;
  if (p < end && *p == '.') {
    const char *q = p + 1;
    while (q < end && *q >= '0' && *q <= '9') q++;
    if (int_digits == 0 && q == p + 1) return 0;
    is_float = 1;
    p = q;
  } else if (int_digits == 0) {
    return 0;
  }
  if (p < end && (*p == 'e' || *p == 'E')) {
    const char *q = p + 1;
    if (q < end && (*q == '-' || *q == '+')) q++;
    if (q < end && *q >= '0' && *q <= '9') {
      while (q < end && *q >= '0' && *q <= '9') q++;
      is_float = 1;
      p = q;
    }
  }
  const char *num_end = p;
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\v' || *p == '\f')) p++;
  if (p != end) {
    if (!trailing) return 0;
    *trailing = 1;
  }
  char buf[400];
  size_t n = (size_t)(num_end - start);
  if (n >= sizeof buf) n = sizeof buf - 1;
  memcpy(buf, start, n);
  buf[n] = 0;
  if (!is_float) {
    errno = 0;
    long long v = strtoll(buf, NULL, 10);
    if (errno != ERANGE) {
      *l = v;
      return 2;
    }
  }
  *d = strtod(buf, NULL);
  return 1;
}

/* An operand of arithmetic as a LONG or DOUBLE (zendi_try_convert_scalar_to_number); a non-numeric string or an array
 * raises the TypeError of the operator OPNAME with the other operand OTHER. */
static PV to_number_op(const PV *v0, const char *opname, const PV *a, const PV *b) {
  const PV *v = deref(v0);
  PV r = {0};
  switch (v->tag) {
    case PHP_LONG:
    case PHP_DOUBLE: return *v;
    case PHP_NULL:
    case PHP_FALSE: set_long(&r, 0); return r;
    case PHP_TRUE: set_long(&r, 1); return r;
    case PHP_STRING: {
      int64_t l;
      double d;
      int trailing;
      int k = numeric_str(str(v)->s, str(v)->len, &l, &d, &trailing);
      if (k == 0) break;
      if (trailing) warnf("A non-numeric value encountered");
      if (k == 2) set_long(&r, l);
      else set_double(&r, d);
      return r;
    }
    default: break;
  }
  fatalf("TypeError", "Unsupported operand types: %s %s %s", type_name(deref(a)), opname, type_name(deref(b)));
}

static double num_d(const PV *n) { return n->tag == PHP_LONG ? (double)n->v : dbl(n); }

/* zval_get_long: silent conversions (casts, %, bitwise operands after the type check). */
static int64_t dtol(double d) {
  if (!isfinite(d) || d >= 9223372036854775808.0 || d < -9223372036854775808.0) return 0;
  return (int64_t)d;
}

int64_t get_long(const PV *v0) {
  const PV *v = deref(v0);
  switch (v->tag) {
    case PHP_LONG: return v->v;
    case PHP_DOUBLE: return dtol(dbl(v));
    case PHP_TRUE: return 1;
    case PHP_STRING: {
      int64_t l;
      double d;
      int trailing;
      int k = numeric_str(str(v)->s, str(v)->len, &l, &d, &trailing);
      return k == 2 ? l : k == 1 ? dtol(d) : 0;
    }
    case PHP_ARRAY: return arr(v)->n ? 1 : 0;
    case PHP_OBJECT: warnf("Object of class %s could not be converted to int", obj(v)->cls->name->s); return 1;
    case PHP_RESOURCE: return res_of(v)->id;
    default: return 0;
  }
}

double get_double(const PV *v0) {
  const PV *v = deref(v0);
  switch (v->tag) {
    case PHP_LONG: return (double)v->v;
    case PHP_DOUBLE: return dbl(v);
    case PHP_TRUE: return 1;
    case PHP_STRING: {
      int64_t l;
      double d;
      int trailing;
      int k = numeric_str(str(v)->s, str(v)->len, &l, &d, &trailing);
      return k == 2 ? (double)l : k == 1 ? d : 0;
    }
    case PHP_ARRAY: return arr(v)->n ? 1 : 0;
    case PHP_OBJECT: warnf("Object of class %s could not be converted to float", obj(v)->cls->name->s); return 1;
    case PHP_RESOURCE: return (double)res_of(v)->id;
    default: return 0;
  }
}

int phprt_truthy(const PV *v0) {
  const PV *v = deref(v0);
  switch (v->tag) {
    case PHP_TRUE: return 1;
    case PHP_LONG: return v->v != 0;
    case PHP_DOUBLE: return dbl(v) != 0.0;
    case PHP_STRING: return !(str(v)->len == 0 || (str(v)->len == 1 && str(v)->s[0] == '0'));
    case PHP_ARRAY: return arr(v)->n > 0;
    case PHP_OBJECT: return 1;
    case PHP_RESOURCE: return 1;
    default: return 0;
  }
}

int phprt_isset(const PV *v) {
  if (v->tag == PHP_REFERENCE) v = &ref_of(v)->val;
  return v->tag != PHP_UNDEF && v->tag != PHP_NULL;
}

/* ---------------------------------------------------------------- comparison */

static int norm3(int64_t d) { return d < 0 ? -1 : d > 0 ? 1 : 0; }
static int cmp_d(double a, double b) { return a == b ? 0 : a < b ? -1 : 1; }
static int cmp_bytes(const PStr *a, const PStr *b) {
  int64_t n = a->len < b->len ? a->len : b->len;
  int c = memcmp(a->s, b->s, (size_t)n);
  if (c) return c < 0 ? -1 : 1;
  return norm3(a->len - b->len);
}


/* A number against a string (compare_longs_to_string, compare_doubles_to_string). */
static int cmp_num_str(const PV *n, const PStr *s) {
  int64_t l;
  double d;
  if (n->tag == PHP_DOUBLE && isnan(dbl(n))) return 1;  /* NAN does not compare */
  int k = numeric_str(s->s, s->len, &l, &d, NULL);
  if (k == 2 && n->tag == PHP_LONG) return n->v == l ? 0 : n->v < l ? -1 : 1;
  if (k) return cmp_d(num_d(n), k == 2 ? (double)l : d);
  return cmp_bytes(to_str(n), s);
}

static int cmp_arrays(const PArr *a, const PArr *b) {
  if (a->n != b->n) return a->n < b->n ? -1 : 1;
  for (int64_t e = 0; e < a->n; e++) {
    int64_t f = arr_find(b, &a->keys[e]);
    if (f < 0) return 1;
    int c = compare(&a->vals[e], &b->vals[f]);
    if (c) return c;
  }
  return 0;
}

/* zend_compare: -1, 0 or 1 (1 also for values that do not compare). */
int compare(const PV *a0, const PV *b0) {
  const PV *a = deref(a0), *b = deref(b0);
  unsigned ta = a->tag, tb = b->tag;
  if (ta == PHP_OBJECT || tb == PHP_OBJECT) {
    if (ta == PHP_OBJECT && tb == PHP_OBJECT) return compare_objects(obj(a), obj(b));
    const PV *o = ta == PHP_OBJECT ? a : b, *x = ta == PHP_OBJECT ? b : a;
    int sign = ta == PHP_OBJECT ? 1 : -1, c;
    if (x->tag == PHP_NULL) c = 1;
    else if (x->tag == PHP_FALSE || x->tag == PHP_TRUE) c = x->tag == PHP_TRUE ? 0 : 1;
    else if (x->tag == PHP_STRING && obj(o)->cls->tostring) c = cmp_bytes(obj_to_str(obj(o)), str(x));
    else if (x->tag == PHP_LONG || x->tag == PHP_DOUBLE) {
      warnf("Object of class %s could not be converted to %s", obj(o)->cls->name->s, x->tag == PHP_LONG ? "int" : "float");
      c = cmp_d(1.0, num_d(x));
    } else c = 1;
    return sign * c;
  }
  if (ta == PHP_RESOURCE || tb == PHP_RESOURCE) {
    /* a resource compares as its id */
    PV x = *a, y = *b;
    if (ta == PHP_RESOURCE) set_long(&x, res_of(a)->id);
    if (tb == PHP_RESOURCE) set_long(&y, res_of(b)->id);
    return compare(&x, &y);
  }
  if (ta == PHP_LONG && tb == PHP_LONG) return a->v == b->v ? 0 : a->v < b->v ? -1 : 1;
  if ((ta == PHP_LONG || ta == PHP_DOUBLE) && (tb == PHP_LONG || tb == PHP_DOUBLE)) return cmp_d(num_d(a), num_d(b));
  if (ta == PHP_ARRAY && tb == PHP_ARRAY) return cmp_arrays(arr(a), arr(b));
  if (ta == PHP_STRING && tb == PHP_STRING) {
    int64_t l1, l2;
    double d1, d2;
    int k1 = numeric_str(str(a)->s, str(a)->len, &l1, &d1, NULL);
    int k2 = k1 ? numeric_str(str(b)->s, str(b)->len, &l2, &d2, NULL) : 0;
    if (k1 && k2) {
      if (k1 == 2 && k2 == 2) return l1 == l2 ? 0 : l1 < l2 ? -1 : 1;
      return cmp_d(k1 == 2 ? (double)l1 : d1, k2 == 2 ? (double)l2 : d2);
    }
    return cmp_bytes(str(a), str(b));
  }
  if (ta == PHP_NULL && tb == PHP_STRING) return str(b)->len ? -1 : 0;
  if (ta == PHP_STRING && tb == PHP_NULL) return str(a)->len ? 1 : 0;
  if ((ta == PHP_LONG || ta == PHP_DOUBLE) && tb == PHP_STRING) return cmp_num_str(a, str(b));
  if (ta == PHP_STRING && (tb == PHP_LONG || tb == PHP_DOUBLE)) {
    /* NAN does not compare: 1 whichever side it is on, so <, <=, > and >= are all false */
    if (tb == PHP_DOUBLE && isnan(dbl(b))) return 1;
    return -cmp_num_str(b, str(a));
  }
  if (ta < PHP_TRUE) return phprt_truthy(b) ? -1 : 0;
  if (ta == PHP_TRUE) return phprt_truthy(b) ? 0 : 1;
  if (tb < PHP_TRUE) return phprt_truthy(a) ? 1 : 0;
  if (tb == PHP_TRUE) return phprt_truthy(a) ? 0 : -1;
  if (ta == PHP_ARRAY) return 1;
  if (tb == PHP_ARRAY) return -1;
  return 1;
}

int identical(const PV *a0, const PV *b0) {
  const PV *a = deref(a0), *b = deref(b0);
  if (a->tag != b->tag) return 0;
  switch (a->tag) {
    case PHP_LONG: return a->v == b->v;
    case PHP_DOUBLE: return dbl(a) == dbl(b);
    case PHP_STRING: return str(a)->len == str(b)->len && memcmp(str(a)->s, str(b)->s, (size_t)str(a)->len) == 0;
    case PHP_ARRAY: {
      const PArr *x = arr(a), *y = arr(b);
      if (x == y) return 1;
      if (x->n != y->n) return 0;
      for (int64_t e = 0; e < x->n; e++)
        if (!key_eq(&x->keys[e], &y->keys[e]) || !identical(&x->vals[e], &y->vals[e])) return 0;
      return 1;
    }
    case PHP_OBJECT: return obj(a) == obj(b);
    case PHP_RESOURCE: return res_of(a) == res_of(b);
    default: return 1;
  }
}

/* ---------------------------------------------------------------- operators */

PStr *concat(const PStr *a, const PStr *b) {
  PStr *p = xalloc(sizeof(PStr) + (size_t)(a->len + b->len) + 1);
  p->s = (char *)(p + 1);
  p->buf = NULL;
  p->shared = 0;
  p->len = a->len + b->len;
  memcpy(p->s, a->s, (size_t)a->len);
  memcpy(p->s + a->len, b->s, (size_t)b->len);
  p->s[p->len] = 0;
  return p;
}

/* A .= B: in place when A's bytes end its buffer and no other value holds A, else into a new buffer with room to
 * grow (so a loop of .= copies each byte a bounded number of times). */
static PStr *append(PStr *a, const PStr *b) {
  int64_t n = a->len + b->len;
  PBuf *f = a->buf;
  if (!(f && !a->shared && a->len == f->used && n + 1 <= f->cap)) {
    int64_t cap = n + 1 < 64 ? 64 : (n + 1) * 2;
    f = xalloc(sizeof(PBuf) + (size_t)cap);
    f->cap = cap;
    memcpy(f->data, a->s, (size_t)a->len);
  }
  memcpy(f->data + a->len, b->s, (size_t)b->len);
  f->data[n] = 0;
  f->used = n;
  PStr *p = xalloc(sizeof(PStr));
  p->len = n;
  p->s = f->data;
  p->buf = f;
  p->shared = 0;
  return p;
}

static void pow_op(PV *r, PV x, PV y) {
  if (x.tag == PHP_LONG && y.tag == PHP_LONG && y.v >= 0) {
    int64_t base = x.v, e = y.v, acc = 1;
    int overflow = 0;
    while (e > 0 && !overflow) {
      if (e & 1) overflow |= __builtin_mul_overflow(acc, base, &acc);
      e >>= 1;
      if (e > 0) overflow |= __builtin_mul_overflow(base, base, &base);
    }
    if (!overflow) {
      set_long(r, acc);
      return;
    }
  }
  set_double(r, pow(num_d(&x), num_d(&y)));
}

static const char *op_text(int op) {
  switch (op) {
    case PHPOP_ADD: return "+";
    case PHPOP_SUB: return "-";
    case PHPOP_MUL: return "*";
    case PHPOP_DIV: return "/";
    case PHPOP_MOD: return "%";
    case PHPOP_POW: return "**";
    case PHPOP_BAND: return "&";
    case PHPOP_BOR: return "|";
    case PHPOP_BXOR: return "^";
    case PHPOP_SL: return "<<";
    case PHPOP_SR: return ">>";
    default: return "?";
  }
}

/* An integer operand of %, <<, >>, &, |, ^: arrays are a TypeError; the rest converts (zval_get_long). */
static int64_t int_operand(const PV *v, int op, const PV *a, const PV *b) {
  if (deref(v)->tag == PHP_ARRAY)
    fatalf("TypeError", "Unsupported operand types: %s %s %s", type_name(deref(a)), op_text(op), type_name(deref(b)));
  v = deref(v);  /* a global of the main script is a reference */
  if (v->tag == PHP_STRING) {
    int64_t l;
    double d;
    int trailing;
    if (!numeric_str(str(v)->s, str(v)->len, &l, &d, &trailing))
      fatalf("TypeError", "Unsupported operand types: %s %s %s", type_name(deref(a)), op_text(op), type_name(deref(b)));
    if (trailing) warnf("A non-numeric value encountered");
    if (numeric_str(str(v)->s, str(v)->len, &l, &d, NULL) == 1 && !(isfinite(d) && d == floor(d) && fabs(d) < 9.2e18))
      deprecatedf("Implicit conversion from float-string \"%.*s\" to int loses precision", (int)str(v)->len,
                  str(v)->s);
  } else if (deref(v)->tag == PHP_DOUBLE) {
    double d = dbl(deref(v));
    if (!(isfinite(d) && d == floor(d) && fabs(d) < 9.2e18)) {
      char buf[64];
      fmt_double(d, 17, 1, buf);
      deprecatedf("Implicit conversion from float %s to int loses precision", buf);
    }
  }
  return get_long(v);
}

void phprt_binop(int op, PV *dst, const PV *a, const PV *b) {
  PV r = {0};
  switch (op) {
    case PHPOP_ADD:
    case PHPOP_SUB:
    case PHPOP_MUL: {
      if (op == PHPOP_ADD && deref(a)->tag == PHP_ARRAY && deref(b)->tag == PHP_ARRAY) {
        PArr *x = arr_copy(arr(deref(a)));
        const PArr *y = arr(deref(b));
        for (int64_t e = 0; e < y->n; e++)
          if (arr_find(x, &y->keys[e]) < 0) phprt_assign(arr_lookup_w(x, &y->keys[e]), &y->vals[e]);
        set_parr(&r, x);
        break;
      }
      PV x = to_number_op(a, op_text(op), a, b), y = to_number_op(b, op_text(op), a, b);
      if (x.tag == PHP_LONG && y.tag == PHP_LONG) {
        int64_t v;
        int of = op == PHPOP_ADD ? __builtin_add_overflow(x.v, y.v, &v)
                 : op == PHPOP_SUB ? __builtin_sub_overflow(x.v, y.v, &v)
                                   : __builtin_mul_overflow(x.v, y.v, &v);
        if (!of) {
          set_long(&r, v);
          break;
        }
      }
      double p = num_d(&x), q = num_d(&y);
      set_double(&r, op == PHPOP_ADD ? p + q : op == PHPOP_SUB ? p - q : p * q);
      break;
    }
    case PHPOP_DIV: {
      PV x = to_number_op(a, "/", a, b), y = to_number_op(b, "/", a, b);
      if (num_d(&y) == 0) phprt_fatal("DivisionByZeroError", "Division by zero");
      if (x.tag == PHP_LONG && y.tag == PHP_LONG && !(x.v == INT64_MIN && y.v == -1) && x.v % y.v == 0) {
        set_long(&r, x.v / y.v);
        break;
      }
      set_double(&r, num_d(&x) / num_d(&y));
      break;
    }
    case PHPOP_MOD: {
      int64_t x = int_operand(a, op, a, b), y = int_operand(b, op, a, b);
      if (y == 0) phprt_fatal("DivisionByZeroError", "Modulo by zero");
      set_long(&r, y == -1 ? 0 : x % y);
      break;
    }
    case PHPOP_POW: {
      PV x = to_number_op(a, "**", a, b), y = to_number_op(b, "**", a, b);
      pow_op(&r, x, y);
      break;
    }
    case PHPOP_CONCAT:
      /* `$s .= x` (the destination is the left operand): appended in place when it can be */
      if (dst == a && deref(a)->tag == PHP_STRING && deref(b)->tag == PHP_STRING) {
        set_pstr(&r, append(str(deref(a)), str(deref(b))));
        break;
      }
      if (dst == a && deref(a)->tag == PHP_STRING) {
        PStr *bs = to_str(b);
        set_pstr(&r, append(str(deref(a)), bs));
        break;
      }
      set_pstr(&r, concat(to_str(a), to_str(b)));
      break;
    case PHPOP_BAND:
    case PHPOP_BOR:
    case PHPOP_BXOR: {
      if (deref(a)->tag == PHP_STRING && deref(b)->tag == PHP_STRING) {
        /* bytewise: & and ^ as long as the shorter string, | as long as the longer */
        const PStr *x = str(deref(a)), *y = str(deref(b));
        if (op != PHPOP_BOR && x->len > y->len) { const PStr *t = x; x = y; y = t; }
        if (op == PHPOP_BOR && x->len < y->len) { const PStr *t = x; x = y; y = t; }
        PStr *o = new_str(x->s, x->len);
        for (int64_t i = 0; i < y->len && i < x->len; i++)
          o->s[i] = (char)(op == PHPOP_BAND ? (x->s[i] & y->s[i]) : op == PHPOP_BOR ? (x->s[i] | y->s[i])
                                                                                    : (x->s[i] ^ y->s[i]));
        set_pstr(&r, o);
        break;
      }
      int64_t x = int_operand(a, op, a, b), y = int_operand(b, op, a, b);
      set_long(&r, op == PHPOP_BAND ? (x & y) : op == PHPOP_BOR ? (x | y) : (x ^ y));
      break;
    }
    case PHPOP_SL:
    case PHPOP_SR: {
      int64_t x = int_operand(a, op, a, b), y = int_operand(b, op, a, b);
      if (y < 0) phprt_fatal("ArithmeticError", "Bit shift by negative number");
      if (op == PHPOP_SL) set_long(&r, y >= 64 ? 0 : (int64_t)((uint64_t)x << y));
      else set_long(&r, y >= 64 ? (x < 0 ? -1 : 0) : x >> y);
      break;
    }
    case PHPOP_EQ: set_bool(&r, compare(a, b) == 0); break;
    case PHPOP_NE: set_bool(&r, compare(a, b) != 0); break;
    case PHPOP_IDENTICAL: set_bool(&r, identical(a, b)); break;
    case PHPOP_NOT_IDENTICAL: set_bool(&r, !identical(a, b)); break;
    case PHPOP_LT: set_bool(&r, compare(a, b) < 0); break;
    case PHPOP_LE: set_bool(&r, compare(a, b) <= 0); break;
    case PHPOP_GT: set_bool(&r, compare(b, a) < 0); break;  /* PHP compiles a > b as b < a */
    case PHPOP_GE: set_bool(&r, compare(b, a) <= 0); break;
    case PHPOP_SPACESHIP: set_long(&r, compare(a, b)); break;
    default: phprt_fatal("Error", "unknown binary operator");
  }
  *W(dst) = r;
}

static PArr *to_array(const PV *v) {
  if (v->tag == PHP_OBJECT) return obj_props_array(obj(v), NULL, 1);
  PArr *a = new_arr(1);
  if (v->tag != PHP_NULL && v->tag != PHP_UNDEF) phprt_assign(arr_append(a), v);
  return a;
}

void phprt_unop(int op, PV *dst, const PV *a0) {
  const PV *a = deref(a0);
  PV r = {0};  /* phprt_binop writes it through W(), which reads the tag */
  switch (op) {
    case PHPOP_NEG:
    case PHPOP_PLUS: {
      PV m = {0};
      set_long(&m, op == PHPOP_NEG ? -1 : 1);
      phprt_binop(PHPOP_MUL, &r, a, &m);
      break;
    }
    case PHPOP_BNOT:
      if (a->tag == PHP_LONG) set_long(&r, ~a->v);
      else if (a->tag == PHP_DOUBLE) set_long(&r, ~dtol(dbl(a)));
      else fatalf("TypeError", "Cannot perform bitwise not on %s", type_name(a));
      break;
    case PHPOP_NOT: set_bool(&r, !phprt_truthy(a)); break;
    case PHPOP_CAST_INT: set_long(&r, get_long(a)); break;
    case PHPOP_CAST_DOUBLE: set_double(&r, get_double(a)); break;
    case PHPOP_CAST_STRING: set_pstr(&r, to_str(a)); break;
    case PHPOP_CAST_BOOL: set_bool(&r, phprt_truthy(a)); break;
    case PHPOP_CAST_ARRAY:
      if (a->tag == PHP_ARRAY) phprt_assign(&r, a);
      else if (a->tag == PHP_OBJECT &&
               (phprt_instanceof_name(a, "ArrayObject") || phprt_instanceof_name(a, "ArrayIterator"))) {
        /* their storage, as php's (runtime/spl.php keeps it in a private property) */
        PCall c;
        phprt_resolve_method(&c, a, "getArrayCopy", NULL);
        memset(&r, 0, sizeof r);
        phprt_call(&c, &r, NULL, 0);
      } else set_parr(&r, to_array(a));
      break;
    case PHPOP_CAST_OBJECT: {
      if (a->tag == PHP_OBJECT) {
        r = *a;
        break;
      }
      PObj *o = new_obj(find_class("stdClass", 8));
      if (a->tag == PHP_ARRAY) {
        const PArr *s = arr(a);
        for (int64_t e = 0; e < s->n; e++) {
          if (s->vals[e].tag == PHP_UNDEF) continue;
          PStr *k = to_str(&s->keys[e]);
          *arr_set_cstr(o->props, k->s) = pv_copy(deref(&s->vals[e]));
        }
      } else if (a->tag != PHP_NULL && a->tag != PHP_UNDEF) {
        phprt_assign(arr_set_cstr(o->props, "scalar"), a);
      }
      set_pobj(&r, o);
      break;
    }
    default: phprt_fatal("Error", "unknown unary operator");
  }
  *W(dst) = r;
}

/* ++ on a non-numeric string: the Perl-style increment ("a" -> "b", "Az" -> "Ba", "zz" -> "aaa"). */
static PStr *str_inc(const PStr *s) {
  if (s->len == 0) return new_str("1", 1);
  PStr *p = new_str(s->s, s->len);
  int64_t i = p->len - 1;
  char carry = 0;
  for (; i >= 0; i--) {
    char c = p->s[i];
    if (c >= 'a' && c <= 'z') {
      if (c == 'z') { p->s[i] = 'a'; carry = 'a'; continue; }
      p->s[i]++; carry = 0; break;
    } else if (c >= 'A' && c <= 'Z') {
      if (c == 'Z') { p->s[i] = 'A'; carry = 'A'; continue; }
      p->s[i]++; carry = 0; break;
    } else if (c >= '0' && c <= '9') {
      if (c == '9') { p->s[i] = '0'; carry = '1'; continue; }
      p->s[i]++; carry = 0; break;
    } else {
      carry = 0;
      break;
    }
  }
  if (i < 0 && carry) {
    char lead[1] = {carry};
    return concat(new_str(lead, 1), p);
  }
  return p;
}

static PStr *str_dec(const PStr *s) {
  PStr *p = new_str(s->s, s->len);
  int64_t i = p->len - 1;
  for (; i >= 0; i--) {
    switch (p->s[i]) {
      case 'a': p->s[i] = 'z'; continue;
      case 'A': p->s[i] = 'Z'; continue;
      case '0': p->s[i] = '9'; continue;
      default: p->s[i]--; break;
    }
    break;
  }
  if (i < 0 || (p->len > 1 && p->s[0] == '0')) return new_str(p->s + 1, p->len - 1);
  return p;
}

void phprt_incdec(int op, PV *var, PV *dst) {
  var = W(var);
  PV old = *deref(var), nv;
  int inc = op == PHPOP_PRE_INC || op == PHPOP_POST_INC;
  if (var->tag == PHP_UNDEF) warnf("Undefined variable");
  switch (old.tag) {
    case PHP_NULL: if (inc) set_long(&nv, 1); else set_null(&nv); break;
    case PHP_LONG:
      if (inc ? old.v == INT64_MAX : old.v == INT64_MIN) set_double(&nv, (double)old.v + (inc ? 1.0 : -1.0));
      else set_long(&nv, old.v + (inc ? 1 : -1));
      break;
    case PHP_DOUBLE: set_double(&nv, dbl(&old) + (inc ? 1 : -1)); break;
    case PHP_STRING: {
      int64_t l;
      double d;
      int k = numeric_str(str(&old)->s, str(&old)->len, &l, &d, NULL);
      PV n = {0}, one = {0};
      if (k == 2) set_long(&n, l);
      else if (k == 1) set_double(&n, d);
      if (k) {
        set_long(&one, 1);
        phprt_binop(inc ? PHPOP_ADD : PHPOP_SUB, &nv, &n, &one);
      } else if (inc) {
        set_pstr(&nv, str_inc(str(&old)));
      } else {
        if (str(&old)->len == 0) set_long(&nv, -1);
        else nv = old;
      }
      break;
    }
    case PHP_FALSE:
    case PHP_TRUE: nv = old; break;
    default: fatalf("TypeError", "Cannot %s %s", inc ? "increment" : "decrement", type_name(&old));
  }
  *var = nv;
  if (dst) {
    if (op == PHPOP_PRE_INC || op == PHPOP_PRE_DEC) phprt_assign(dst, &nv);
    else *dst = old;
  }
}

/* All of the program's output: into the innermost output buffer (ob_start), else to stdout. */
typedef struct {
  Buf b;
  PV cb;     /* ob_start's callback, or null */
  int flags; /* PHP_OUTPUT_HANDLER_STARTED once the callback has seen a chunk */
  int64_t chunk; /* ob_start's chunk size (ob_get_status) */
} ObLevel;
static ObLevel *obs;
static int nobs, capobs;
int phprt_output_started;           /* headers_sent() */
static const char *output_file = ""; /* where the first byte went out */
static int output_line;

void phprt_out(const char *p, int64_t n) {
  if (n <= 0) return;
  if (nobs) {
    buf_put(&obs[nobs - 1].b, p, n);
    return;
  }
  if (!phprt_output_started) {
    phprt_output_started = 1;
    output_file = phprt_file ? phprt_file : "";
    output_line = phprt_line;
  }
  fwrite(p, 1, (size_t)n, stdout);
}

void phprt_echo(const PV *v) {
  PStr *s = to_str(v);
  phprt_out(s->s, s->len);
}

/* ---------------------------------------------------------------- calls */

/* The caller's place, for the errors of a user function's arguments: ", called in F on line N". */
const char *called_in(void) {
  static char buf[4200];
  if (phprt_caller_line <= 0) return "";
  snprintf(buf, sizeof buf, ", called in %s on line %d", phprt_file, phprt_caller_line);
  return buf;
}

static const char *passed_in(void) {
  static char buf[4200];
  if (phprt_caller_line <= 0) return "";
  snprintf(buf, sizeof buf, " in %s on line %d", phprt_file, phprt_caller_line);
  return buf;
}

void phprt_check_args(const char *name, int nargs, int required, int total) {
  if (nargs < required)
    fatalf("ArgumentCountError", "Too few arguments to function %s(), %d passed%s and %s %d expected", name, nargs,
           passed_in(), required == total ? "exactly" : "at least", required);
}

static const char *phptype_name(int type) {
  static const char *names[] = {"", "int", "float", "string", "bool", "array", "mixed", "void", "callable",
                                "iterable", "object", "", "static", "null", "false", "true"};
  return names[type];
}

int coerce_core(PV *x, int type, int strict) {
  int ok = 0;
  switch (type) {
    case PHPTYPE_INT:
      if (x->tag == PHP_LONG) ok = 1;
      else if (strict) break;
      else if (x->tag == PHP_DOUBLE) {
        double d = dbl(x);
        if (isfinite(d) && d == floor(d) && fabs(d) < 9.2e18) { set_long(x, (int64_t)d); ok = 1; }
        else if (isfinite(d) && fabs(d) < 9.2e18) {
          char buf[64];
          fmt_double(d, 17, 1, buf);
          fprintf(stderr, "PHP Deprecated:  Implicit conversion from float %s to int loses precision\n", buf);
          set_long(x, (int64_t)d);
          ok = 1;
        }
      } else if (x->tag == PHP_TRUE || x->tag == PHP_FALSE) { set_long(x, x->tag == PHP_TRUE); ok = 1; }
      else if (x->tag == PHP_STRING) {
        int64_t l;
        double d;
        int k = numeric_str(str(x)->s, str(x)->len, &l, &d, NULL);
        if (k == 2) { set_long(x, l); ok = 1; }
        else if (k == 1 && d == floor(d) && fabs(d) < 9.2e18) { set_long(x, (int64_t)d); ok = 1; }
      }
      break;
    case PHPTYPE_FLOAT:
      if (x->tag == PHP_DOUBLE) ok = 1;
      else if (x->tag == PHP_LONG) { set_double(x, (double)x->v); ok = 1; }
      else if (strict) break;
      else if (x->tag == PHP_TRUE || x->tag == PHP_FALSE) { set_double(x, x->tag == PHP_TRUE); ok = 1; }
      else if (x->tag == PHP_STRING) {
        int64_t l;
        double d;
        int k = numeric_str(str(x)->s, str(x)->len, &l, &d, NULL);
        if (k) { set_double(x, k == 2 ? (double)l : d); ok = 1; }
      }
      break;
    case PHPTYPE_STRING:
      if (x->tag == PHP_STRING) ok = 1;
      else if (x->tag == PHP_OBJECT) { if (obj(x)->cls->tostring) { set_pstr(x, to_str(x)); ok = 1; } }
      else if (!strict && x->tag != PHP_ARRAY && x->tag != PHP_NULL) { set_pstr(x, to_str(x)); ok = 1; }
      break;
    case PHPTYPE_BOOL:
      if (x->tag == PHP_TRUE || x->tag == PHP_FALSE) ok = 1;
      else if (!strict && x->tag != PHP_ARRAY && x->tag != PHP_NULL && x->tag != PHP_OBJECT) { set_bool(x, phprt_truthy(x)); ok = 1; }
      break;
    case PHPTYPE_ARRAY: ok = x->tag == PHP_ARRAY; break;
    case PHPTYPE_VOID: ok = 1; break;
    case PHPTYPE_NULL: ok = x->tag == PHP_NULL; break;
  }
  return ok;
}

void phprt_coerce(PV *v, int type, int nullable, int strict, const char *fname, int argno, const char *pname) {
  PV *x = W(v);
  if (x->tag == PHP_UNDEF) set_null(x);
  if (type == PHPTYPE_MIXED) return;
  if (x->tag == PHP_NULL && nullable) return;
  int ok = coerce_core(x, type, strict);
  if (ok) return;
  const char *given = x->tag == PHP_TRUE || x->tag == PHP_FALSE ? "bool" : type_name(x);
  if (type == PHPTYPE_NULL) nullable = 0;
  if (argno == 0)
    fatalf("TypeError", "%s(): Return value must be of type %s%s, %s returned", fname, nullable ? "?" : "",
           phptype_name(type), given);
  else
    fatalf("TypeError", "%s(): Argument #%d ($%s) must be of type %s%s, %s given%s", fname, argno, pname,
           nullable ? "?" : "", phptype_name(type), given, called_in());
}

void phprt_exit(const PV *status) {
  extern void phprt_shutdown(void);
  int code = 0;
  if (status) {
    const PV *s = deref(status);
    if (s->tag == PHP_LONG) code = (int)s->v;
    else phprt_echo(s);
  }
  phprt_shutdown();
  fflush(stdout);
  exit(code);
}

/* ---------------------------------------------------------------- printing */

void buf_put(Buf *b, const char *s, int64_t n) {
  if (b->n + n + 1 > b->cap) {
    b->cap = (b->n + n + 1) * 2;
    b->p = realloc(b->p, (size_t)b->cap);
    if (!b->p) xalloc((size_t)-1);
  }
  memcpy(b->p + b->n, s, (size_t)n);
  b->n += n;
  b->p[b->n] = 0;
}
void buf_puts(Buf *b, const char *s) { buf_put(b, s, (int64_t)strlen(s)); }
void buf_pad(Buf *b, int n, char c) {
  for (int i = 0; i < n; i++) buf_put(b, &c, 1);
}
PStr *buf_str(Buf *b) {
  PStr *s = new_str(b->p ? b->p : "", b->n);
  free(b->p);
  return s;
}

/* var_export's text (php_var_export_ex). */
static void export_str(Buf *b, const char *s, int64_t n) {
  buf_puts(b, "'");
  for (int64_t i = 0; i < n; i++) {
    if (s[i] == 0) buf_puts(b, "' . \"\\0\" . '");
    else if (s[i] == '\'' || s[i] == '\\') {
      buf_put(b, "\\", 1);
      buf_put(b, &s[i], 1);
    } else buf_put(b, &s[i], 1);
  }
  buf_puts(b, "'");
}

static void var_export(Buf *b, const PV *v0, int level) {
  const PV *v = deref(v0);
  char tmp[64];
  switch (v->tag) {
    case PHP_RESOURCE: warnf("var_export does not handle resources"); buf_puts(b, "NULL"); break;
    case PHP_NULL: buf_puts(b, "NULL"); break;
    case PHP_FALSE: buf_puts(b, "false"); break;
    case PHP_TRUE: buf_puts(b, "true"); break;
    case PHP_LONG:
      if (v->v == INT64_MIN) buf_puts(b, "-9223372036854775807-1");
      else {
        snprintf(tmp, sizeof tmp, "%lld", (long long)v->v);
        buf_puts(b, tmp);
      }
      break;
    case PHP_DOUBLE:
      fmt_double(dbl(v), 17, 1, tmp);
      buf_puts(b, tmp);
      if (!strpbrk(tmp, ".EN")) buf_puts(b, ".0");
      break;
    case PHP_STRING: export_str(b, str(v)->s, str(v)->len); break;
    case PHP_ARRAY: {
      PArr *a = arr(v);
      if (level > 1) {
        buf_puts(b, "\n");
        buf_pad(b, level - 1, ' ');
      }
      buf_puts(b, "array (\n");
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        buf_pad(b, level + 1, ' ');
        if (a->keys[e].tag == PHP_LONG) {
          snprintf(tmp, sizeof tmp, "%lld", (long long)a->keys[e].v);
          buf_puts(b, tmp);
        } else {
          export_str(b, str(&a->keys[e])->s, str(&a->keys[e])->len);
        }
        buf_puts(b, " => ");
        var_export(b, &a->vals[e], level + 2);
        buf_puts(b, ",\n");
      }
      if (level > 1) buf_pad(b, level - 1, ' ');
      buf_puts(b, ")");
      break;
    }
    case PHP_OBJECT: {
      PObj *o = obj(v);
      if (level > 1) {
        buf_puts(b, "\n");
        buf_pad(b, level - 1, ' ');
      }
      if (o->cls->flags & PHPCLASS_ENUM) {
        int64_t e = arr_find_cstr(o->props, "name");
        buf_puts(b, "\\");
        buf_puts(b, o->cls->name->s);
        buf_puts(b, "::");
        if (e >= 0) buf_puts(b, str(deref(&o->props->vals[e]))->s);
        break;
      }
      int std = strcmp(o->cls->lname->s, "stdclass") == 0;
      if (std) buf_puts(b, "(object) array(\n");
      else {
        buf_puts(b, "\\");
        buf_puts(b, o->cls->name->s);
        buf_puts(b, "::__set_state(array(\n");
      }
      PArr *p = o->props;
      for (int64_t e = 0; p && e < p->n; e++) {
        if (p->vals[e].tag == PHP_UNDEF || deref(&p->vals[e])->tag == PHP_UNDEF) continue;
        buf_pad(b, level + 2, ' ');
        if (p->keys[e].tag == PHP_LONG) {
          snprintf(tmp, sizeof tmp, "%lld", (long long)p->keys[e].v);
          buf_puts(b, tmp);
        } else {
          const char *k = str(&p->keys[e])->s, *last = strrchr(k, '\1');
          if (last) k = last + 1;
          export_str(b, k, (int64_t)strlen(k));
        }
        buf_puts(b, " => ");
        var_export(b, &p->vals[e], level + 2);
        buf_puts(b, ",\n");
      }
      if (level > 1) buf_pad(b, level - 1, ' ');
      buf_puts(b, std ? ")" : "))");
      break;
    }
    default: buf_puts(b, "NULL"); break;
  }
}

static void var_dump(Buf *b, const PV *v0, int indent) {
  const PV *v = deref(v0);
  char tmp[64];
  buf_pad(b, indent, ' ');
  /* an element or property that shares a reference shows it */
  if (indent > 0 && v0->tag == PHP_REFERENCE && ref_of(v0)->rc > 1) buf_puts(b, "&");
  switch (v->tag) {
    case PHP_NULL: buf_puts(b, "NULL\n"); break;
    case PHP_RESOURCE:
      snprintf(tmp, sizeof tmp, "resource(%lld) of type (%s)\n", (long long)res_of(v)->id, res_of(v)->type);
      buf_puts(b, tmp);
      break;
    case PHP_FALSE: buf_puts(b, "bool(false)\n"); break;
    case PHP_TRUE: buf_puts(b, "bool(true)\n"); break;
    case PHP_LONG: snprintf(tmp, sizeof tmp, "int(%lld)\n", (long long)v->v); buf_puts(b, tmp); break;
    case PHP_DOUBLE:
      fmt_double(dbl(v), 17, 1, tmp);
      buf_puts(b, "float(");
      buf_puts(b, tmp);
      buf_puts(b, ")\n");
      break;
    case PHP_STRING:
      snprintf(tmp, sizeof tmp, "string(%lld) \"", (long long)str(v)->len);
      buf_puts(b, tmp);
      buf_put(b, str(v)->s, str(v)->len);
      buf_puts(b, "\"\n");
      break;
    case PHP_ARRAY: {
      const PArr *a = arr(v);
      snprintf(tmp, sizeof tmp, "array(%lld) {\n", (long long)a->n);
      buf_puts(b, tmp);
      for (int64_t e = 0; e < a->n; e++) {
        buf_pad(b, indent + 2, ' ');
        if (a->keys[e].tag == PHP_LONG) {
          snprintf(tmp, sizeof tmp, "[%lld]=>\n", (long long)a->keys[e].v);
          buf_puts(b, tmp);
        } else {
          buf_puts(b, "[\"");
          buf_put(b, str(&a->keys[e])->s, str(&a->keys[e])->len);
          buf_puts(b, "\"]=>\n");
        }
        var_dump(b, &a->vals[e], indent + 2);
      }
      buf_pad(b, indent, ' ');
      buf_puts(b, "}\n");
      break;
    }
    case PHP_OBJECT: {
      PObj *o = obj(v);
      if (o->cls->flags & PHPCLASS_ENUM) {
        int64_t ne = arr_find_cstr(o->props, "name");
        const PV *name = ne >= 0 ? &o->props->vals[ne] : NULL;
        buf_puts(b, "enum(");
        buf_puts(b, o->cls->name->s);
        buf_puts(b, "::");
        if (name) buf_put(b, str(deref(name))->s, str(deref(name))->len);
        buf_puts(b, ")\n");
        break;
      }
      if (o->cls == phprt_closure_class) {
        PArr *info = obj_props_array(o, NULL, 0);
        snprintf(tmp, sizeof tmp, "object(Closure)#%lld (%lld) {\n", (long long)o->id, (long long)info->n);
        buf_puts(b, tmp);
        for (int64_t e = 0; e < info->n; e++) {
          buf_pad(b, indent + 2, ' ');
          buf_puts(b, "[\"");
          buf_put(b, str(&info->keys[e])->s, str(&info->keys[e])->len);
          buf_puts(b, "\"]=>\n");
          var_dump(b, &info->vals[e], indent + 2);
        }
        buf_pad(b, indent, ' ');
        buf_puts(b, "}\n");
        break;
      }
      int64_t n = 0;
      for (int64_t e = 0; e < o->props->n; e++)
        if (o->props->vals[e].tag != PHP_UNDEF) n++;
      buf_puts(b, "object(");
      buf_puts(b, o->cls->name->s);
      snprintf(tmp, sizeof tmp, ")#%lld (%lld) {\n", (long long)o->id, (long long)n);
      buf_puts(b, tmp);
      for (int64_t e = 0; e < o->props->n; e++) {
        const PV *k = &o->props->keys[e];
        const PProp *pi = obj_prop_info(o, str(k));
        const PStr *kn = pi ? pi->name : str(k);
        buf_pad(b, indent + 2, ' ');
        buf_puts(b, "[\"");
        buf_put(b, kn->s, kn->len);
        buf_puts(b, "\"");
        if (pi && (pi->flags & PHPM_PROTECTED)) buf_puts(b, ":protected");
        if (pi && (pi->flags & PHPM_PRIVATE)) {
          buf_puts(b, ":\"");
          buf_puts(b, pi->decl->name->s);
          buf_puts(b, "\":private");
        }
        buf_puts(b, "]=>\n");
        if (o->props->vals[e].tag == PHP_UNDEF) {
          buf_pad(b, indent + 2, ' ');
          buf_puts(b, "uninitialized(");
          buf_puts(b, pi && pi->type ? pi->type : "mixed");
          buf_puts(b, ")\n");
        } else {
          var_dump(b, &o->props->vals[e], indent + 2);
        }
      }
      buf_pad(b, indent, ' ');
      buf_puts(b, "}\n");
      break;
    }
    default: buf_puts(b, "(unknown)\n");
  }
}

static void print_r(Buf *b, const PV *v0, int indent) {
  const PV *v = deref(v0);
  if (v->tag != PHP_ARRAY && v->tag != PHP_OBJECT) {
    PStr *s = to_str(v);
    buf_put(b, s->s, s->len);
    return;
  }
  PObj *o = v->tag == PHP_OBJECT ? obj(v) : NULL;
  const PArr *a = o ? (o->cls == phprt_closure_class ? obj_props_array(o, NULL, 0) : o->props) : arr(v);
  if (o && (o->cls->flags & PHPCLASS_ENUM)) {
    /* Suit Enum:string (a backed enum names its value's type) */
    buf_puts(b, o->cls->name->s);
    buf_puts(b, " Enum");
    int64_t ve = arr_find_cstr(o->props, "value");
    const PV *val = ve >= 0 ? &o->props->vals[ve] : NULL;
    if (val) buf_puts(b, deref(val)->tag == PHP_LONG ? ":int" : ":string");
    buf_puts(b, "\n");
  } else if (o) {
    buf_puts(b, o->cls->name->s);
    buf_puts(b, " Object\n");
  } else {
    buf_puts(b, "Array\n");
  }
  buf_pad(b, indent, ' ');
  buf_puts(b, "(\n");
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    buf_pad(b, indent + 4, ' ');
    buf_puts(b, "[");
    PStr *k = to_str(&a->keys[e]);
    const PProp *pi = o && o->cls != phprt_closure_class ? obj_prop_info(o, k) : NULL;
    if (pi) k = pi->name;
    buf_put(b, k->s, k->len);
    if (o && o->cls != phprt_closure_class) {
      if (pi && (pi->flags & PHPM_PROTECTED)) buf_puts(b, ":protected");
      if (pi && (pi->flags & PHPM_PRIVATE)) {
        buf_puts(b, ":");
        buf_puts(b, pi->decl->name->s);
        buf_puts(b, ":private");
      }
    }
    buf_puts(b, "] => ");
    print_r(b, &a->vals[e], indent + 8);
    buf_puts(b, "\n");
  }
  buf_pad(b, indent, ' ');
  buf_puts(b, ")\n");
}

/* php_formatted_print (ext/standard/formatted_print.c) for d u f F s x X o b c e E g G h H and %%. */
static PStr *format(PV *args, int nargs, const char *fname) {
  const PStr *f = to_str(&args[0]);
  Buf b = {0};
  int next = 1;
  for (int64_t i = 0; i < f->len; i++) {
    char c = f->s[i];
    if (c != '%') {
      buf_put(&b, &c, 1);
      continue;
    }
    if (++i >= f->len) phprt_fatal("ValueError", "Missing format specifier at end of string");
    if (f->s[i] == '%') {
      buf_put(&b, "%", 1);
      continue;
    }
    int argn = -1;
    {
      int64_t j = i;
      int n = 0;
      while (j < f->len && f->s[j] >= '0' && f->s[j] <= '9') n = n * 10 + (f->s[j++] - '0');
      if (j < f->len && j > i && f->s[j] == '$') {
        if (n == 0) phprt_fatal("ValueError", "Argument number specifier must be greater than zero and less than 2147483647");
        argn = n;
        i = j + 1;
      }
    }
    int left = 0, plus = 0;
    char pad = ' ';
    for (;; i++) {
      if (i >= f->len) phprt_fatal("ValueError", "Missing format specifier at end of string");
      char fl = f->s[i];
      if (fl == '-') left = 1;
      else if (fl == '+') plus = 1;
      else if (fl == '0') pad = '0';
      else if (fl == ' ') pad = ' ';
      else if (fl == '\'') {
        if (++i >= f->len) phprt_fatal("ValueError", "Missing padding character");
        pad = f->s[i];
      } else break;
    }
    int width = 0, prec = -1;
    while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') width = width * 10 + (f->s[i++] - '0');
    if (i < f->len && f->s[i] == '.') {
      prec = 0;
      i++;
      while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') prec = prec * 10 + (f->s[i++] - '0');
    }
    if (i >= f->len) phprt_fatal("ValueError", "Missing format specifier at end of string");
    char conv = f->s[i];
    int an = argn > 0 ? argn : next++;
    if (an >= nargs) fatalf("ArgumentCountError", "%d arguments are required, %d given", an + 1, nargs);
    const PV *arg = deref(&args[an]);
    char tmp[512];
    const char *body = tmp;
    int64_t blen;
    int neg = 0;
    int significant = conv == 'g' || conv == 'G' || conv == 'h' || conv == 'H';
    double fp = 0.0;
    if (conv && strchr("fFeEgGhH", conv)) {
      fp = get_double(arg);
      if (!isfinite(fp)) {
        const char *word = isnan(fp) ? "NaN" : "INF";
        /* PHP skips width for non-finite numbers and applies this sign rule with zero padding. */
        if (!left && pad == '0' && (fp < 0 || plus)) {
          char sign = fp < 0 ? '-' : '+';
          buf_put(&b, &sign, 1);
          buf_put(&b, word + 1, 2);
        } else buf_put(&b, word, 3);
        continue;
      }
    }
    switch (conv) {
      case 'd': {
        int64_t l = get_long(arg);
        if (l < 0) neg = 1;
        snprintf(tmp, sizeof tmp, "%s%lld", (!neg && plus) ? "+" : "", (long long)l);
        break;
      }
      case 'u': snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)get_long(arg)); break;
      case 'f':
      case 'F': {
        if (fp < 0) neg = 1;
        snprintf(tmp, sizeof tmp, "%s%.*f", (!neg && plus) ? "+" : "", prec < 0 ? 6 : (prec > 53 ? 53 : prec), fp);
        break;
      }
      case 'e':
      case 'E': {
        char t[400];
        if (fp < 0) neg = 1;
        snprintf(t, sizeof t, "%.*e", prec < 0 ? 6 : (prec > 53 ? 53 : prec), fp);
        char *e = strchr(t, 'e');
        int ex = atoi(e + 1);
        *e = 0;
        snprintf(tmp, sizeof tmp, "%s%s%c%c%d", (!neg && plus) ? "+" : "", t, conv, ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
        break;
      }
      case 'g': case 'G': case 'h': case 'H': {
        neg = signbit(fp);
        int digits = prec < 0 ? 6 : prec == 0 ? 1 : prec;
        if (digits > 53) {
          noticef("%s(): Requested precision of %d digits was truncated to PHP maximum of 53 digits", fname, digits);
          digits = 53;
        }
        char *number = tmp;
        if (plus && !neg) *number++ = '+';
        fmt_double(fp, digits, 0, number);
        if (conv == 'g' || conv == 'h') {
          char *exponent = strchr(number, 'E');
          if (exponent) *exponent = 'e';
        }
        break;
      }
      case 's': {
        PStr *s = to_str(arg);
        body = s->s;
        blen = s->len;
        if (prec >= 0 && prec < blen) blen = prec;
        goto emit;
      }
      case 'x': snprintf(tmp, sizeof tmp, "%llx", (unsigned long long)get_long(arg)); break;
      case 'X': snprintf(tmp, sizeof tmp, "%llX", (unsigned long long)get_long(arg)); break;
      case 'o': snprintf(tmp, sizeof tmp, "%llo", (unsigned long long)get_long(arg)); break;
      case 'b': {
        uint64_t u = (uint64_t)get_long(arg);
        char t[65];
        int n = 0;
        do { t[n++] = (char)('0' + (u & 1)); u >>= 1; } while (u);
        for (int k = 0; k < n; k++) tmp[k] = t[n - 1 - k];
        tmp[n] = 0;
        break;
      }
      case 'c': tmp[0] = (char)get_long(arg); tmp[1] = 0; blen = 1; goto emit;
      default: fatalf("ValueError", "Unknown format specifier \"%c\"", conv);
    }
    blen = (int64_t)strlen(tmp);
  emit:
    if (blen >= width) {
      buf_put(&b, body, blen);
    } else if (left) {
      buf_put(&b, body, blen);
      buf_pad(&b, (int)(width - blen), pad == '0' && conv != 's' && !significant ? ' ' : pad);
    } else if (pad == '0' && (neg || (plus && conv != 's')) && conv != 's') {
      buf_put(&b, body, 1);
      buf_pad(&b, (int)(width - blen), '0');
      buf_put(&b, body + 1, blen - 1);
    } else {
      buf_pad(&b, (int)(width - blen), pad);
      buf_put(&b, body, blen);
    }
  }
  return buf_str(&b);
}

/* ---------------------------------------------------------------- builtins */

enum {
#define BUILTIN(id, name, min, max, byref) B_##id,
#include "../php_builtins.inc"
#undef BUILTIN
  B_COUNT_
};

static PArr *arg_array(const PV *v, const char *fn, int n, const char *pname) {
  const PV *a = deref(v);
  if (a->tag != PHP_ARRAY)
    fatalf("TypeError", "%s(): Argument #%d ($%s) must be of type array, %s given", fn, n, pname, type_name(a));
  return arr(a);
}

static PV *ref_target(PV *v, const char *fn) {
  if (v->tag != PHP_REFERENCE) fatalf("Error", "%s(): Argument #1 could not be passed by reference", fn);
  return &ref_of(v)->val;
}

static PArr *ref_array(PV *v, const char *fn) {
  PV *t = ref_target(v, fn);
  if (t->tag != PHP_ARRAY)
    fatalf("TypeError", "%s(): Argument #1 ($array) must be of type array, %s given", fn, type_name(t));
  return separate(t);
}

static int natcmp(PStr *a, PStr *b, int fold);
/* sort()'s FLAGS: SORT_REGULAR 0, SORT_NUMERIC 1, SORT_STRING 2, SORT_NATURAL 6; | SORT_FLAG_CASE 8 */
static int sort_flags;

static int flag_compare(const PV *a, const PV *b) {
  int kind = sort_flags & ~8, fold = sort_flags & 8;
  if (kind == 0) return compare(a, b);
  if (kind == 1) {
    double x = get_double(deref(a)), y = get_double(deref(b));
    return x < y ? -1 : x > y;
  }
  PStr *x = to_str(deref(a)), *y = to_str(deref(b));
  if (kind == 6) return natcmp(x, y, fold);
  int64_t n = x->len < y->len ? x->len : y->len;
  int c = 0;
  for (int64_t i = 0; i < n && !c; i++) {
    int p = (unsigned char)x->s[i], q = (unsigned char)y->s[i];
    if (fold) { p = tolower(p); q = tolower(q); }
    c = p - q;
  }
  if (!c) c = x->len < y->len ? -1 : x->len > y->len;
  return c < 0 ? -1 : c > 0;
}

static void stable_sort(PV *v, int64_t n, int reverse) {
  if (n < 2) return;
  PV *tmp = xalloc(sizeof(PV) * (size_t)n);
  for (int64_t w = 1; w < n; w *= 2) {
    for (int64_t lo = 0; lo < n; lo += 2 * w) {
      int64_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
      int64_t i = lo, j = mid, k = lo;
      while (i < mid && j < hi) {
        int c = flag_compare(&v[i], &v[j]);
        if (reverse) c = -c;
        tmp[k++] = c <= 0 ? v[i++] : v[j++];
      }
      while (i < mid) tmp[k++] = v[i++];
      while (j < hi) tmp[k++] = v[j++];
    }
    memcpy(v, tmp, sizeof(PV) * (size_t)n);
  }
  free(tmp);
}

/* The array A with its integer keys renumbered from 0 (string keys kept). */
static void renumber(PArr *a) {
  a->next = INT64_MIN;
  int64_t k = 0;
  for (int64_t e = 0; e < a->n; e++)
    if (a->keys[e].tag == PHP_LONG) set_long(&a->keys[e], k++);
  if (k) a->next = k;
  rehash(a);
}

/* _php_math_round of PHP 8.3 (with its pre-rounding), half away from zero. */
static double round_helper(double v) { return v >= 0.0 ? floor(v + 0.5) : ceil(v - 0.5); }
static double php_round(double value, int places) {
  if (!isfinite(value) || value == 0.0) return value;
  int precision_places = 14 - (int)floor(log10(fabs(value)));
  double f1 = pow(10.0, fabs((double)places)), tmp;
  if (precision_places > places && precision_places - 15 < places) {
    double f2 = pow(10.0, fabs((double)precision_places));
    tmp = precision_places >= 0 ? value * f2 : value / f2;
    tmp = round_helper(tmp);
    int use = places - precision_places;
    if (use < -4 * DBL_DIG) use = -4 * DBL_DIG;
    tmp = tmp / pow(10.0, fabs((double)use));
  } else {
    tmp = places >= 0 ? value * f1 : value / f1;
    if (fabs(tmp) >= 1e15) return value;
  }
  if (fabs(tmp - round_helper(tmp)) >= 1e-15) tmp = round_helper(tmp);
  tmp = places > 0 ? tmp / f1 : tmp * f1;
  return tmp;
}

static const struct {
  const char *name;
  int min, max, byref;
} builtin_info[] = {
#define BUILTIN(id, name, min, max, byref) {name, min, max, byref},
#include "../php_builtins.inc"
#undef BUILTIN
};

int builtin_lookup(const char *lname) {
  for (int i = 0; i < B_COUNT_; i++)
    if (strcmp(builtin_info[i].name, lname) == 0) return i;
  return -1;
}

const char *builtin_name(int id) {
  return id >= 0 && id < B_COUNT_ ? builtin_info[id].name : NULL;
}
int64_t builtin_byref(int id) { return builtin_info[id].byref; }

/* A builtin called through a value (a callable): its argument count is checked here (the front end checks direct calls). */
void builtin_call(int id, PV *ret, PV *args, int nargs) {
  int mn = builtin_info[id].min, mx = builtin_info[id].max;
  if (nargs < mn || (mx >= 0 && nargs > mx)) {
    const char *how = mx < 0 ? "at least" : mn == mx ? "exactly" : nargs < mn ? "at least" : "at most";
    int want = nargs < mn ? mn : mx;
    fatalf("ArgumentCountError", "%s() expects %s %d argument%s, %d given", builtin_info[id].name, how, want,
           want == 1 ? "" : "s", nargs);
  }
  phprt_builtin(id, ret, args, nargs);
}

static int lib_builtin(int id, PV *r, PV *args, int nargs);
static int web_builtin(int id, PV *r, PV *args, int nargs);
static FILE *php_input(void);
static int http_header_builtin(int id, PV *r, PV *args, int nargs);
static int session_builtin(int id, PV *r, PV *args, int nargs);
#include "phprt_builtins_json.inc"
#include "phprt_builtins_pcre.inc"
#include "phprt_highlight.inc"
#include "phprt_builtins_sys.inc"
#include "phprt_builtins_more.inc"
#include "phprt_builtins_lib.inc"
#include "phprt_builtins_web.inc"
#include "phprt_builtins_ext.inc"
#include "phprt_http.inc"
#include "phprt_session.inc"

/* The builtins are spread over dispatchers, each a switch over the ids it has that returns 0 for the others; they are
 * tried in this order, then phprt_builtin's own switch. The one that ran an id is remembered (builtin_owner), so a call
 * of a builtin is one switch, not a walk of all of them. A dispatcher must not decline an id it has (return 0 for some
 * arguments): the remembered one is asked first, and the walk goes on only when it declines. */
typedef int (*BuiltinFn)(int id, PV *r, PV *args, int nargs);
static BuiltinFn const builtin_chain[] = {more_builtin, sys_builtin, pcre_builtin, json_builtin, lib_builtin,
                                          web_builtin, phprt_ext_builtin, openssl_builtin, password_builtin,
                                          phprt_reflect_builtin};
enum { N_CHAIN = sizeof builtin_chain / sizeof builtin_chain[0], OWN_SWITCH = N_CHAIN + 1 };
static unsigned char builtin_owner[B_COUNT_]; /* 0: not known yet; K + 1: builtin_chain[K]; OWN_SWITCH */

void phprt_builtin(int id, PV *ret, PV *args, int nargs) {
  PV r = {0};
  set_null(&r);
  int o = builtin_owner[id];
  if (o != OWN_SWITCH) {
    if (o && builtin_chain[o - 1](id, &r, args, nargs)) {
      *W(ret) = r;
      return;
    }
    for (int k = 0; k < N_CHAIN; k++)
      if (k + 1 != o && builtin_chain[k](id, &r, args, nargs)) {
        builtin_owner[id] = (unsigned char)(k + 1);
        *W(ret) = r;
        return;
      }
    builtin_owner[id] = OWN_SWITCH;
  }
  switch (id) {
    case B_STRLEN: set_long(&r, to_str(&args[0])->len); break;
    case B_COUNT: {
      const PV *a = deref(&args[0]);
      if (a->tag == PHP_OBJECT && instance_of_class(obj(a)->cls, phprt_class("Countable"))) {
        PCall c;
        phprt_resolve_method(&c, a, "count", NULL);
        phprt_call(&c, &r, NULL, 0);
        set_long(&r, get_long(&r));
        break;
      }
      if (a->tag != PHP_ARRAY)
        fatalf("TypeError", "count(): Argument #1 ($value) must be of type Countable|array, %s given", type_name(a));
      if (nargs > 1 && get_long(&args[1]) == 1) {
        /* COUNT_RECURSIVE: the elements of the nested arrays too */
        PArr *stack[64];
        int sp = 0;
        int64_t n = 0;
        stack[sp++] = arr(a);
        while (sp) {
          PArr *x = stack[--sp];
          for (int64_t e = 0; e < x->n; e++) {
            if (x->vals[e].tag == PHP_UNDEF) continue;
            n++;
            const PV *v = deref(&x->vals[e]);
            if (v->tag == PHP_ARRAY && sp < 64) stack[sp++] = arr(v);
          }
        }
        set_long(&r, n);
        break;
      }
      set_long(&r, arr(a)->n);
      break;
    }
    case B_STR_INCREMENT:
    case B_STR_DECREMENT: {
      int increment = id == B_STR_INCREMENT;
      const char *fn = increment ? "str_increment" : "str_decrement";
      PV arg = *deref(&args[0]);
      if (!phprt_strict && arg.tag == PHP_NULL) {
        deprecatedf("%s(): Passing null to parameter #1 ($string) of type string is deprecated", fn);
        set_pstr(&arg, cstr(""));
      } else if (arg.tag != PHP_STRING &&
                 (phprt_strict || arg.tag == PHP_RESOURCE || !coerce_core(&arg, PHPTYPE_STRING, 0))) {
        fatalf("TypeError", "%s(): Argument #1 ($string) must be of type string, %s given", fn, type_name(&arg));
      }
      const PStr *s = str(&arg);
      if (!s->len) fatalf("ValueError", "%s(): Argument #1 ($string) cannot be empty", fn);
      for (int64_t i = 0; i < s->len; i++) {
        unsigned char c = s->s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
          fatalf("ValueError", "%s(): Argument #1 ($string) must be composed only of alphanumeric ASCII characters", fn);
      }
      if (!increment && (s->s[0] == '0' || (s->len == 1 && (s->s[0] == 'a' || s->s[0] == 'A'))))
        fatalf("ValueError", "str_decrement(): Argument #1 ($string) \"%s\" is out of decrement range", s->s);
      set_pstr(&r, increment ? str_inc(s) : str_dec(s));
      break;
    }
    case B_STR_REPEAT: {
      PStr *s = to_str(&args[0]);
      int64_t n = get_long(&args[1]);
      if (n < 0) phprt_fatal("ValueError", "str_repeat(): Argument #2 ($times) must be greater than or equal to 0");
      Buf b = {0};
      buf_put(&b, "", 0);
      for (int64_t i = 0; i < n; i++) buf_put(&b, s->s, s->len);
      set_pstr(&r, buf_str(&b));
      break;
    }
    case B_INTDIV: {
      int64_t x = get_long(&args[0]), y = get_long(&args[1]);
      if (y == 0) phprt_fatal("DivisionByZeroError", "Division by zero");
      if (x == INT64_MIN && y == -1) phprt_fatal("ArithmeticError", "Division of PHP_INT_MIN by -1 is not an integer");
      set_long(&r, x / y);
      break;
    }
    case B_ABS: {
      PV n = to_number_op(&args[0], "abs", &args[0], &args[0]);
      if (n.tag == PHP_LONG) {
        if (n.v == INT64_MIN) set_double(&r, -(double)n.v);
        else set_long(&r, n.v < 0 ? -n.v : n.v);
      } else {
        set_double(&r, fabs(dbl(&n)));
      }
      break;
    }
    case B_MAX:
    case B_MIN: {
      const PV *vals = args;
      int64_t n = nargs;
      const char *fn = id == B_MAX ? "max" : "min";
      if (nargs == 1) {
        PArr *a = arg_array(&args[0], fn, 1, "value");
        if (a->n == 0) fatalf("ValueError", "%s(): Argument #1 ($value) must contain at least one element", fn);
        vals = a->vals;
        n = a->n;
      }
      const PV *best = &vals[0];
      for (int64_t i = 1; i < n; i++) {
        int c = compare(&vals[i], best);
        if (id == B_MAX ? c > 0 : c < 0) best = &vals[i];
      }
      phprt_assign(&r, best);
      break;
    }
    case B_IMPLODE: {
      PStr *sep;
      PArr *a;
      if (nargs == 1) {
        sep = new_str("", 0);
        a = arg_array(&args[0], "implode", 1, "array");
      } else if (deref(&args[0])->tag == PHP_ARRAY) {
        a = arr(deref(&args[0]));
        sep = to_str(&args[1]);
      } else {
        sep = to_str(&args[0]);
        a = arg_array(&args[1], "implode", 2, "array");
      }
      Buf b = {0};
      buf_put(&b, "", 0);
      for (int64_t e = 0; e < a->n; e++) {
        if (e) buf_put(&b, sep->s, sep->len);
        PStr *s = to_str(&a->vals[e]);
        buf_put(&b, s->s, s->len);
      }
      set_pstr(&r, buf_str(&b));
      break;
    }
    case B_EXPLODE: {
      PStr *sep = to_str(&args[0]), *s = to_str(&args[1]);
      if (sep->len == 0) phprt_fatal("ValueError", "explode(): Argument #1 ($separator) cannot be empty");
      int64_t limit = nargs > 2 ? get_long(&args[2]) : INT64_MAX;
      if (limit == 0) limit = 1;
      PArr *a = new_arr(4);
      int64_t start = 0;
      for (int64_t i = 0; i + sep->len <= s->len;) {
        if (limit > 0 && a->n + 1 >= limit) break; /* the last element holds the rest */
        if (memcmp(s->s + i, sep->s, (size_t)sep->len) == 0) {
          set_pstr(arr_append(a), new_str(s->s + start, i - start));
          i += sep->len;
          start = i;
        } else {
          i++;
        }
      }
      set_pstr(arr_append(a), new_str(s->s + start, s->len - start));
      if (limit < 0) { /* all but the last -LIMIT */
        PArr *b = new_arr(4);
        for (int64_t e = 0; e < a->n + limit; e++) *arr_append(b) = a->vals[e];
        a = b;
      }
      set_parr(&r, a);
      break;
    }
    case B_SQRT: set_double(&r, sqrt(get_double(&args[0]))); break;
    case B_FLOOR: set_double(&r, floor(get_double(&args[0]))); break;
    case B_CEIL: set_double(&r, ceil(get_double(&args[0]))); break;
    case B_ROUND: {
      int places = nargs > 1 ? (int)get_long(&args[1]) : 0;
      int64_t mode = nargs > 2 ? get_long(&args[2]) : 1; /* PHP_ROUND_HALF_UP */
      double x = get_double(&args[0]);
      if (mode == 1 || mode < 1 || mode > 4) {
        set_double(&r, php_round(x, places));
      } else {
        double f = pow(10.0, places), v = x * f, fl = floor(v), diff = v - fl;
        double res;
        if (fabs(diff - 0.5) > 1e-9) res = round(v);
        else if (mode == 2) res = x < 0 ? fl + 1 : fl;                        /* HALF_DOWN: toward zero */
        else if (mode == 3) res = fmod(fl, 2.0) == 0 ? fl : fl + 1;           /* HALF_EVEN */
        else res = fmod(fl, 2.0) != 0 ? fl : fl + 1;                          /* HALF_ODD */
        set_double(&r, res / f);
      }
      break;
    }
    case B_POW: phprt_binop(PHPOP_POW, &r, &args[0], &args[1]); break;
    case B_INTVAL: {
      int64_t base = nargs > 1 ? get_long(&args[1]) : 10;
      const PV *v = deref(&args[0]);
      if (base == 10 || v->tag != PHP_STRING) {
        phprt_unop(PHPOP_CAST_INT, &r, &args[0]);
        break;
      }
      const char *s = str(v)->s;
      while (isspace((unsigned char)*s)) s++;
      int neg = 0;
      if (*s == '-' || *s == '+') neg = *s++ == '-';
      if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) { base = 2; s += 2; }
        else if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) { base = 8; s += 2; }
        else if (s[0] == '0') base = 8;
        else base = 10;
      } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
      else if (base == 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) s += 2;
      else if (base == 8 && s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) s += 2;
      errno = 0;
      long long x = strtoll(s, NULL, (int)base);
      if (errno == ERANGE) x = neg ? INT64_MIN : INT64_MAX;
      else if (neg) x = -x;
      set_long(&r, x);
      break;
    }
    case B_FLOATVAL: phprt_unop(PHPOP_CAST_DOUBLE, &r, &args[0]); break;
    case B_STRVAL: phprt_unop(PHPOP_CAST_STRING, &r, &args[0]); break;
    case B_BOOLVAL: phprt_unop(PHPOP_CAST_BOOL, &r, &args[0]); break;
    case B_IS_INT: set_bool(&r, deref(&args[0])->tag == PHP_LONG); break;
    case B_IS_FLOAT: set_bool(&r, deref(&args[0])->tag == PHP_DOUBLE); break;
    case B_IS_STRING: set_bool(&r, deref(&args[0])->tag == PHP_STRING); break;
    case B_IS_BOOL: set_bool(&r, deref(&args[0])->tag == PHP_TRUE || deref(&args[0])->tag == PHP_FALSE); break;
    case B_IS_ARRAY: set_bool(&r, deref(&args[0])->tag == PHP_ARRAY); break;
    case B_IS_NULL: set_bool(&r, deref(&args[0])->tag == PHP_NULL); break;
    case B_IS_NUMERIC: {
      const PV *a = deref(&args[0]);
      int64_t l;
      double d;
      set_bool(&r, a->tag == PHP_LONG || a->tag == PHP_DOUBLE ||
                       (a->tag == PHP_STRING && numeric_str(str(a)->s, str(a)->len, &l, &d, NULL)));
      break;
    }
    case B_GETTYPE: {
      static const char *names[] = {"NULL", "NULL", "boolean", "boolean", "integer", "double", "string", "array", "object", "resource"};
      const PV *gv = deref(&args[0]);
      set_pstr(&r, cstr(gv->tag == PHP_RESOURCE && res_of(gv)->closed ? "resource (closed)" : names[gv->tag]));
      break;
    }
    case B_VAR_EXPORT: {
      Buf b = {0};
      var_export(&b, &args[0], 1);
      if (nargs > 1 && phprt_truthy(&args[1])) {
        set_pstr(&r, buf_str(&b));
      } else {
        phprt_out(b.p, b.n);
        free(b.p);
      }
      break;
    }
    case B_VAR_DUMP:
      for (int i = 0; i < nargs; i++) {
        Buf b = {0};
        var_dump(&b, &args[i], 0);
        phprt_out(b.p, b.n);
        free(b.p);
      }
      break;
    case B_PRINT_R: {
      Buf b = {0};
      buf_put(&b, "", 0);
      print_r(&b, &args[0], 0);
      if (nargs > 1 && phprt_truthy(&args[1])) {
        set_pstr(&r, buf_str(&b));
        break;
      }
      phprt_out(b.p, b.n);
      free(b.p);
      set_bool(&r, 1);
      break;
    }
    case B_ARRAY_KEYS:
    case B_ARRAY_VALUES: {
      PArr *a = arg_array(&args[0], id == B_ARRAY_KEYS ? "array_keys" : "array_values", 1, "array");
      PArr *o = new_arr(a->n);
      if (id == B_ARRAY_KEYS && nargs > 1) {
        /* the keys of the values == (=== when STRICT) to the search value */
        int strict = nargs > 2 && phprt_truthy(&args[2]);
        for (int64_t e = 0; e < a->n; e++) {
          PV t = {0};
          phprt_binop(strict ? PHPOP_IDENTICAL : PHPOP_EQ, &t, &a->vals[e], &args[1]);
          if (phprt_truthy(&t)) phprt_assign(arr_append(o), &a->keys[e]);
        }
        set_parr(&r, o);
        break;
      }
      for (int64_t e = 0; e < a->n; e++) {
        if (id == B_ARRAY_KEYS) phprt_assign(arr_append(o), &a->keys[e]);
        else elem_copy(arr_append(o), &a->vals[e]);
      }
      set_parr(&r, o);
      break;
    }
    case B_ARRAY_MERGE: {
      PArr *o = new_arr(4);
      for (int i = 0; i < nargs; i++) {
        PArr *a = arg_array(&args[i], "array_merge", i + 1, "arrays");
        for (int64_t e = 0; e < a->n; e++) {
          PV *slot = a->keys[e].tag == PHP_LONG ? arr_append(o) : arr_lookup_w(o, &a->keys[e]);
          elem_copy(slot, &a->vals[e]);
        }
      }
      set_parr(&r, o);
      break;
    }
    case B_ARRAY_REVERSE: {
      PArr *a = arg_array(&args[0], "array_reverse", 1, "array");
      PArr *o = new_arr(a->n);
      int keep = nargs > 1 && phprt_truthy(&args[1]);
      for (int64_t e = a->n - 1; e >= 0; e--) {
        PV *slot = a->keys[e].tag == PHP_LONG && !keep ? arr_append(o) : arr_lookup_w(o, &a->keys[e]);
        elem_copy(slot, &a->vals[e]);
      }
      set_parr(&r, o);
      break;
    }
    case B_ARRAY_SUM: {
      PArr *a = arg_array(&args[0], "array_sum", 1, "array");
      set_long(&r, 0);
      for (int64_t e = 0; e < a->n; e++) {
        const PV *v = deref(&a->vals[e]);
        if (v->tag == PHP_ARRAY) continue;
        PV n = {0};
        if (v->tag == PHP_LONG || v->tag == PHP_DOUBLE) n = *v;
        else if (v->tag == PHP_DOUBLE) n = *v;
        else {
          int64_t l;
          double d;
          int k = v->tag == PHP_STRING ? numeric_str(str(v)->s, str(v)->len, &l, &d, NULL) : 0;
          if (k == 2) set_long(&n, l);
          else if (k == 1) set_double(&n, d);
          else set_long(&n, get_long(v));
        }
        phprt_binop(PHPOP_ADD, &r, &r, &n);
      }
      break;
    }
    case B_ARRAY_SLICE: {
      PArr *a = arg_array(&args[0], "array_slice", 1, "array");
      int64_t off = get_long(&args[1]), n = a->n;
      int64_t len = (nargs > 2 && deref(&args[2])->tag != PHP_NULL) ? get_long(&args[2]) : n;
      if (off > n) off = n;
      if (off < 0 && (off = n + off) < 0) off = 0;
      if (len < 0) len = n - off + len;
      if (off + len > n) len = n - off;
      PArr *o = new_arr(len > 0 ? len : 1);
      int keep = nargs > 3 && phprt_truthy(&args[3]);
      for (int64_t e = off; e < off + len; e++) {
        PV *slot = a->keys[e].tag == PHP_LONG && !keep ? arr_append(o) : arr_lookup_w(o, &a->keys[e]);
        elem_copy(slot, &a->vals[e]);
      }
      set_parr(&r, o);
      break;
    }
    case B_ARRAY_KEY_EXISTS: {
      PArr *a = arg_array(&args[1], "array_key_exists", 2, "array");
      PV k = norm_key(&args[0]);
      set_bool(&r, arr_find(a, &k) >= 0);
      break;
    }
    case B_IN_ARRAY: {
      PArr *a = arg_array(&args[1], "in_array", 2, "haystack");
      int strict = nargs > 2 && phprt_truthy(&args[2]);
      set_bool(&r, 0);
      for (int64_t e = 0; e < a->n; e++)
        if (strict ? identical(&args[0], &a->vals[e]) : compare(&args[0], &a->vals[e]) == 0) {
          set_bool(&r, 1);
          break;
        }
      break;
    }
    case B_RANGE: {
      const PV *ends[2] = {deref(&args[0]), deref(&args[1])};
      PArr *o = new_arr(4);
      /* php 8.3's range(): a string end is a number when numeric, else its first byte (an empty string is 0); a
       * one-byte numeric string is either (a byte when the other end is a byte too). Bytes give a range of
       * one-byte strings. */
      enum { R_LONG, R_DOUBLE, R_BYTE, R_DIGIT };
      int kind[2];
      int64_t lv[2];
      double dv[2];
      for (int k = 0; k < 2; k++) {
        const PV *e = ends[k];
        kind[k] = e->tag == PHP_DOUBLE ? R_DOUBLE : R_LONG;
        if (e->tag == PHP_STRING) {
          PStr *sv = str(e);
          int t = sv->len ? numeric_str(sv->s, sv->len, &lv[k], &dv[k], NULL) : 2;
          if (!sv->len) lv[k] = 0;
          kind[k] = t == 1 ? R_DOUBLE : t == 2 ? (sv->len == 1 ? R_DIGIT : R_LONG) : R_BYTE;
          if (t == 1) lv[k] = (int64_t)dv[k];
          else dv[k] = (double)lv[k];
          if (kind[k] == R_BYTE || kind[k] == R_DIGIT) dv[k] = (double)(unsigned char)sv->s[0];
          if (kind[k] == R_BYTE && sv->len > 1)
            warnf("range(): Argument #%d ($%s) must be a single byte, subsequent bytes are ignored", k + 1, k ? "end" : "start");
        } else {
          lv[k] = get_long(e);
          dv[k] = get_double(e);
        }
      }
      int is_float = kind[0] == R_DOUBLE || kind[1] == R_DOUBLE || (nargs > 2 && deref(&args[2])->tag == PHP_DOUBLE);
      int bytes = kind[0] >= R_BYTE && kind[1] >= R_BYTE;
      if (bytes && !(nargs > 2 && deref(&args[2])->tag == PHP_DOUBLE && get_double(&args[2]) != floor(get_double(&args[2])))) {
        int64_t a = (int64_t)dv[0], b = (int64_t)dv[1], st = nargs > 2 ? get_long(&args[2]) : 1;
        if (st < 0) st = -st;
        if (st == 0) phprt_fatal("ValueError", "range(): Argument #3 ($step) cannot be 0");
        for (int64_t i = a;; i += a <= b ? st : -st) {
          char ch = (char)i;
          set_pstr(arr_append(o), new_str(&ch, 1));
          if (a <= b ? b - i < st : i - b < st) break;
        }
        set_parr(&r, o);
        break;
      }
      for (int k = 0; k < 2; k++)
        if (kind[k] == R_BYTE) lv[k] = 0, dv[k] = 0; /* a non-numeric string against a number: 0 */
        else if (kind[k] == R_DIGIT) dv[k] = (double)lv[k];
      if (is_float) {
        double a = dv[0], b = dv[1], st = nargs > 2 ? fabs(get_double(&args[2])) : 1.0;
        if (st == 0) phprt_fatal("ValueError", "range(): Argument #3 ($step) cannot be 0");
        int64_t cnt = (int64_t)floor(fabs(b - a) / st);
        for (int64_t i = 0; i <= cnt; i++) set_double(arr_append(o), a < b || a == b ? a + i * st : a - i * st);
      } else {
        int64_t a = lv[0], b = lv[1], st = nargs > 2 ? get_long(&args[2]) : 1;
        if (st < 0) st = -st;
        if (st == 0) phprt_fatal("ValueError", "range(): Argument #3 ($step) cannot be 0");
        if (a <= b) for (int64_t i = a; i <= b; i += st) { set_long(arr_append(o), i); if (b - i < st) break; }
        else for (int64_t i = a; i >= b; i -= st) { set_long(arr_append(o), i); if (i - b < st) break; }
      }
      set_parr(&r, o);
      break;
    }
    case B_STRTOUPPER:
    case B_STRTOLOWER:
    case B_UCFIRST:
    case B_STRREV: {
      PStr *s = to_str(&args[0]);
      PStr *o = new_str(s->s, s->len);
      for (int64_t i = 0; i < o->len; i++) {
        char c = s->s[i];
        if (id == B_STRTOUPPER && c >= 'a' && c <= 'z') o->s[i] = (char)(c - 32);
        if (id == B_STRTOLOWER && c >= 'A' && c <= 'Z') o->s[i] = (char)(c + 32);
        if (id == B_STRREV) o->s[i] = s->s[s->len - 1 - i];
      }
      if (id == B_UCFIRST && o->len && o->s[0] >= 'a' && o->s[0] <= 'z') o->s[0] = (char)(o->s[0] - 32);
      set_pstr(&r, o);
      break;
    }
    case B_SUBSTR: {
      PStr *s = to_str(&args[0]);
      int64_t n = s->len, start = get_long(&args[1]);
      int64_t len = (nargs > 2 && deref(&args[2])->tag != PHP_NULL) ? get_long(&args[2]) : n;
      if (start > n) start = n;
      else if (start < 0 && (start += n) < 0) start = 0;
      if (len < 0) {
        len = n - start + len;
        if (len < 0) len = 0;
      }
      if (len > n - start) len = n - start;
      set_pstr(&r, new_str(s->s + start, len));
      break;
    }
    case B_STRPOS:
    case B_STR_CONTAINS: {
      PStr *h = to_str(&args[0]), *nd = to_str(&args[1]);
      int64_t pos = -1, from = 0;
      if (id == B_STRPOS && nargs > 2) {
        from = get_long(&args[2]);
        if (from < 0) from += h->len;
        if (from < 0 || from > h->len) fatalf("ValueError", "strpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
      }
      for (int64_t i = from; i + nd->len <= h->len; i++)
        if (memcmp(h->s + i, nd->s, (size_t)nd->len) == 0) {
          pos = i;
          break;
        }
      if (id == B_STR_CONTAINS) set_bool(&r, pos >= 0);
      else if (pos < 0) set_bool(&r, 0);
      else set_long(&r, pos);
      break;
    }
    case B_STR_PAD: {
      PStr *s = to_str(&args[0]);
      int64_t len = get_long(&args[1]);
      PStr *pad = nargs > 2 ? to_str(&args[2]) : new_str(" ", 1);
      int64_t type = nargs > 3 ? get_long(&args[3]) : 1; /* STR_PAD_RIGHT */
      if (pad->len == 0) phprt_fatal("ValueError", "str_pad(): Argument #3 ($pad_string) must be a non-empty string");
      if (len <= s->len) {
        set_pstr(&r, s);
        break;
      }
      int64_t total = len - s->len, left = type == 0 ? total : type == 2 ? total / 2 : 0, right = total - left;
      Buf b = {0};
      for (int64_t i = 0; i < left; i++) buf_put(&b, &pad->s[i % pad->len], 1);
      buf_put(&b, s->s, s->len);
      for (int64_t i = 0; i < right; i++) buf_put(&b, &pad->s[i % pad->len], 1);
      set_pstr(&r, buf_str(&b));
      break;
    }
    case B_STR_SPLIT: {
      PStr *s = to_str(&args[0]);
      int64_t n = nargs > 1 ? get_long(&args[1]) : 1;
      if (n < 1) phprt_fatal("ValueError", "str_split(): Argument #2 ($length) must be greater than 0");
      PArr *o = new_arr(4);
      if (s->len == 0) set_pstr(arr_append(o), new_str("", 0));
      for (int64_t i = 0; i < s->len; i += n) set_pstr(arr_append(o), new_str(s->s + i, i + n <= s->len ? n : s->len - i));
      set_parr(&r, o);
      break;
    }
    case B_TRIM: set_pstr(&r, trim_str(to_str(&args[0]), nargs > 1 ? &args[1] : NULL, 1, 1)); break;
    case B_ORD: {
      PStr *s = to_str(&args[0]);
      set_long(&r, s->len ? (unsigned char)s->s[0] : 0);
      break;
    }
    case B_CHR: {
      int64_t c = get_long(&args[0]) % 256;
      if (c < 0) c += 256;
      char ch = (char)c;
      set_pstr(&r, new_str(&ch, 1));
      break;
    }
    case B_DECHEX: {
      char tmp[32];
      snprintf(tmp, sizeof tmp, "%llx", (unsigned long long)get_long(&args[0]));
      set_pstr(&r, cstr(tmp));
      break;
    }
    case B_NUMBER_FORMAT: {
      int dec = nargs > 1 ? (int)get_long(&args[1]) : 0;
      if (dec < 0) dec = 0;
      double d = php_round(get_double(&args[0]), dec);
      PStr *dp = nargs > 2 ? to_str(&args[2]) : NULL, *ts = nargs > 3 ? to_str(&args[3]) : NULL;
      char tmp[400];
      snprintf(tmp, sizeof tmp, "%.*f", dec, fabs(d));
      int is_neg = d < 0 && strspn(tmp, "0.") != strlen(tmp);
      char *dot = strchr(tmp, '.');
      int64_t ilen = dot ? dot - tmp : (int64_t)strlen(tmp);
      Buf b = {0};
      if (is_neg) buf_put(&b, "-", 1);
      for (int64_t i = 0; i < ilen; i++) {
        buf_put(&b, &tmp[i], 1);
        if ((ilen - 1 - i) % 3 == 0 && i != ilen - 1) {
          if (ts) buf_put(&b, ts->s, ts->len);
          else buf_put(&b, ",", 1);
        }
      }
      if (dot && dp) {
        buf_put(&b, dp->s, dp->len);
        buf_puts(&b, dot + 1);
      } else if (dot) {
        buf_puts(&b, dot);
      }
      set_pstr(&r, buf_str(&b));
      break;
    }
    case B_SPRINTF: set_pstr(&r, format(args, nargs, "sprintf")); break;
    case B_PRINTF: {
      PStr *s = format(args, nargs, "printf");
      phprt_out(s->s, s->len);
      set_long(&r, s->len);
      break;
    }
    case B_SORT:
    case B_RSORT: {
      PArr *a = ref_array(&args[0], id == B_SORT ? "sort" : "rsort");
      sort_flags = nargs > 1 ? (int)get_long(&args[1]) : 0;
      stable_sort(a->vals, a->n, id == B_RSORT);
      sort_flags = 0;
      for (int64_t e = 0; e < a->n; e++) set_long(&a->keys[e], e);
      a->next = a->n ? a->n : INT64_MIN;
      rehash(a);
      set_bool(&r, 1);
      break;
    }
    case B_ARRAY_PUSH: {
      PArr *a = ref_array(&args[0], "array_push");
      for (int i = 1; i < nargs; i++) phprt_assign(arr_append(a), &args[i]);
      set_long(&r, a->n);
      break;
    }
    case B_ARRAY_POP:
    case B_ARRAY_SHIFT: {
      PV *t = ref_target(&args[0], id == B_ARRAY_POP ? "array_pop" : "array_shift");
      if (t->tag != PHP_ARRAY) {
        fatalf("TypeError", "%s(): Argument #1 ($array) must be of type array, %s given",
               id == B_ARRAY_POP ? "array_pop" : "array_shift", type_name(deref(t)));
      }
      PArr *a = separate(t);
      if (a->n == 0) break;
      int64_t e = id == B_ARRAY_POP ? a->n - 1 : 0;
      r = a->vals[e];
      PV k = a->keys[e];
      arr_remove(a, e);
      if (id == B_ARRAY_POP) {
        if (k.tag == PHP_LONG && a->next != INT64_MIN && k.v == a->next - 1) a->next--;
      } else {
        renumber(a);
      }
      break;
    }
    default: fatalf("Error", "unknown builtin %d", id);
  }
  *W(ret) = r;
}
