/* The C side of the PHP backend: see nfcpoly_php_shim.h. Built against tools/phpfe/runtime (phprt.h and its internal
 * phprt_int.h, for the layouts of strings, arrays and objects); the program links build/phpfe/phprt.o. */
#include "nfcpoly_php_shim.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "phprt_int.h"

static nfc_php_host_fn g_host;
static void *g_user;
static int g_open, g_started;
static int64_t g_mark[4];

/* ---- the host trampolines: PHP functions (PFn) that call g_host with their number, then throw what it returned ---- */
static void dispatch(long id, PV *ret, PV *args, int nargs, PObj *self) {
  PV r;
  memset(&r, 0, sizeof r);
  if (g_host(g_user, id, args, nargs, self, &r) == 0) {
    *ret = r;
    return;
  }
  phprt_throw(&r); /* the C++ code has returned: only this frame and C frames of the runtime are crossed */
}

/* 1000 trampolines, numbered 1000..1999 in their names (no leading zero), 0..999 as ids */
#define NFC_TR(n) \
  static void nfc_tr_##n(PV *r, PV *a, int c, PObj *s, PClass *k) { (void)k; dispatch(n - 1000L, r, a, c, s); }
#define NFC_TR10(p) NFC_TR(p##0) NFC_TR(p##1) NFC_TR(p##2) NFC_TR(p##3) NFC_TR(p##4) \
  NFC_TR(p##5) NFC_TR(p##6) NFC_TR(p##7) NFC_TR(p##8) NFC_TR(p##9)
#define NFC_TR100(p) NFC_TR10(p##0) NFC_TR10(p##1) NFC_TR10(p##2) NFC_TR10(p##3) NFC_TR10(p##4) \
  NFC_TR10(p##5) NFC_TR10(p##6) NFC_TR10(p##7) NFC_TR10(p##8) NFC_TR10(p##9)
#define NFC_TR1000(p) NFC_TR100(p##0) NFC_TR100(p##1) NFC_TR100(p##2) NFC_TR100(p##3) NFC_TR100(p##4) \
  NFC_TR100(p##5) NFC_TR100(p##6) NFC_TR100(p##7) NFC_TR100(p##8) NFC_TR100(p##9)
NFC_TR1000(1)

#define NFC_TA(n) nfc_tr_##n,
#define NFC_TA10(p) NFC_TA(p##0) NFC_TA(p##1) NFC_TA(p##2) NFC_TA(p##3) NFC_TA(p##4) \
  NFC_TA(p##5) NFC_TA(p##6) NFC_TA(p##7) NFC_TA(p##8) NFC_TA(p##9)
#define NFC_TA100(p) NFC_TA10(p##0) NFC_TA10(p##1) NFC_TA10(p##2) NFC_TA10(p##3) NFC_TA10(p##4) \
  NFC_TA10(p##5) NFC_TA10(p##6) NFC_TA10(p##7) NFC_TA10(p##8) NFC_TA10(p##9)
#define NFC_TA1000(p) NFC_TA100(p##0) NFC_TA100(p##1) NFC_TA100(p##2) NFC_TA100(p##3) NFC_TA100(p##4) \
  NFC_TA100(p##5) NFC_TA100(p##6) NFC_TA100(p##7) NFC_TA100(p##8) NFC_TA100(p##9)
static const PFn g_tramps[1000] = {NFC_TA1000(1)};

long nfc_php_max_trampolines(void) { return 1000; }
static PFn tramp(long id) { return id >= 0 && id < 1000 ? g_tramps[id] : NULL; }

/* ---- protected calls: BODY runs under a handler of its own; a throw comes back here as 2 with the exception ---- */
typedef struct {
  int op;
  const char *name;
  const PV *target;
  PV *args;
  int nargs;
  void *fn;
  long id;
  PV *out;
} Job;

static void run_job(Job *j) {
  PCall c;
  memset(&c, 0, sizeof c);
  switch (j->op) {
    case 0: /* run a file */
      phprt_reg_file(j->name, (PFn)j->fn);
      phprt_run_file(j->out, j->name);
      break;
    case 1: /* call a callable */
      phprt_resolve_callable(&c, j->target);
      phprt_call(&c, j->out, j->args, j->nargs);
      break;
    case 2: /* a method */
      phprt_resolve_method(&c, j->target, j->name, NULL);
      phprt_call(&c, j->out, j->args, j->nargs);
      break;
    case 3: /* a function by name */
      phprt_resolve_fn(&c, j->name, NULL);
      phprt_call(&c, j->out, j->args, j->nargs);
      break;
    case 4: { /* new */
      PV discard;
      memset(&discard, 0, sizeof discard);
      phprt_resolve_new(&c, j->out, phprt_class(j->name), NULL);
      phprt_call(&c, &discard, j->args, j->nargs);
      break;
    }
    case 5: /* a host function */
      phprt_reg_fn(j->name, tramp(j->id), 0, NULL);
      break;
  }
}

static int protect(Job *j) {
  jmp_buf *b = (jmp_buf *)phprt_try_push();
  if (setjmp(*b) == 0) {
    run_job(j);
    phprt_try_pop();
    return 0;
  }
  memset(j->out, 0, sizeof *j->out);
  phprt_exc_take(j->out);
  return 2;
}

static PV *args_copy(const PV *args, int nargs) {
  PV *a = (PV *)calloc((size_t)(nargs > 0 ? nargs : 1), sizeof(PV));
  for (int i = 0; i < nargs; i++) a[i] = args[i];
  return a;
}

static int call_job(int op, const char *name, const PV *target, const PV *args, int nargs, PV *out) {
  Job j;
  memset(&j, 0, sizeof j);
  j.op = op;
  j.name = name;
  j.target = target;
  j.args = args_copy(args, nargs);
  j.nargs = nargs;
  memset(out, 0, sizeof *out);
  j.out = out;
  int rc = protect(&j);
  free(j.args);
  if (rc == 0 && out->tag == PHP_UNDEF) set_null(out);
  return rc;
}

int nfc_php_run_file(const char *path, void *fn, PV *out) {
  Job j;
  memset(&j, 0, sizeof j);
  j.op = 0;
  j.name = path;
  j.fn = fn;
  memset(out, 0, sizeof *out);
  j.out = out;
  int rc = protect(&j);
  if (rc == 0 && out->tag == PHP_UNDEF) set_null(out);
  return rc;
}
int nfc_php_call(const PV *callable, const PV *args, int nargs, PV *out) { return call_job(1, NULL, callable, args, nargs, out); }
int nfc_php_call_method(const PV *obj, const char *name, const PV *args, int nargs, PV *out) {
  return call_job(2, name, obj, args, nargs, out);
}
int nfc_php_call_named(const char *fn, const PV *args, int nargs, PV *out) { return call_job(3, fn, NULL, args, nargs, out); }
int nfc_php_new(const char *cls, const PV *args, int nargs, PV *out) { return call_job(4, cls, NULL, args, nargs, out); }

int nfc_php_def_fn(const char *name, long id, PV *exc) {
  Job j;
  memset(&j, 0, sizeof j);
  j.op = 5;
  j.name = name;
  j.id = id;
  j.out = exc;
  return protect(&j);
}

/* ---- the world of a context ---- */
int nfc_php_open(nfc_php_host_fn fn, void *user) {
  if (g_open) return -1;
  if (!g_started) {
    static char arg0[] = "nfcpoly";
    static char *argv[] = {arg0, NULL};
    g_started = 1;
    phprt_init();
    phprt_init_globals(1, argv, arg0);
  }
  g_open = 1;
  g_host = fn;
  g_user = user;
  phprt_world_mark(g_mark);
  /* a C++ exception inside a script: an Exception, so that `catch (Exception $e)` rescues it */
  PClass *he = phprt_class_begin("NfcPoly\\HostError", "RuntimeException", 0);
  phprt_class_end(he);
  return 0;
}

void nfc_php_close(void) {
  if (!g_open) return;
  nfc_php_flush();
  phprt_world_reset(g_mark);
  g_open = 0;
  g_host = NULL;
  g_user = NULL;
}

void *nfc_php_class_begin(const char *name, const char *parent) {
  if (phprt_class_lookup(name)) return NULL;
  if (parent && !phprt_class_lookup(parent)) return NULL;
  return phprt_class_begin(name, parent, 0);
}
void nfc_php_class_method(void *cls, const char *name, long id, int is_static) {
  phprt_class_method((PClass *)cls, name, tramp(id), PHPM_PUBLIC | (is_static ? PHPM_STATIC : 0), 0, NULL);
}
void nfc_php_class_end(void *cls) { phprt_class_end((PClass *)cls); }
void nfc_php_new_bare(void *cls, PV *out) { set_pobj(out, new_obj((PClass *)cls)); }
void nfc_php_set_global(const char *name, const PV *v) { phprt_assign(phprt_global_slot(name), v); }
void nfc_php_flush(void) { fflush(stdout); }

/* ---- values ---- */
PV *nfc_php_cell(void) { return (PV *)calloc(1, sizeof(PV)); }
void nfc_php_cell_free(PV *c) { free(c); }
void nfc_php_copy(PV *dst, const PV *src) { phprt_copy(dst, deref(src)); }

int nfc_php_kind(const PV *v) {
  switch (deref(v)->tag) {
    case PHP_UNDEF:
    case PHP_NULL: return NFC_PHP_NIL;
    case PHP_FALSE:
    case PHP_TRUE: return NFC_PHP_BOOL;
    case PHP_LONG: return NFC_PHP_INT;
    case PHP_DOUBLE: return NFC_PHP_FLOAT;
    case PHP_STRING: return NFC_PHP_STR;
    case PHP_ARRAY: return NFC_PHP_ARRAY;
    case PHP_OBJECT: return NFC_PHP_OBJECT;
    default: return NFC_PHP_OTHER;
  }
}
int nfc_php_bool(const PV *v) { return deref(v)->tag == PHP_TRUE; }
long long nfc_php_int(const PV *v) { return deref(v)->v; }
double nfc_php_float(const PV *v) { return dbl(deref(v)); }
const char *nfc_php_str_data(const PV *v) { return str(deref(v))->s; }
size_t nfc_php_str_len(const PV *v) { return (size_t)str(deref(v))->len; }
void nfc_php_set_nil(PV *v) { set_null(v); }
void nfc_php_set_bool(PV *v, int b) { set_bool(v, b); }
void nfc_php_set_int(PV *v, long long i) { set_long(v, i); }
void nfc_php_set_float(PV *v, double d) { set_double(v, d); }
void nfc_php_set_str(PV *v, const char *s, size_t n) { phprt_str(v, s, (int64_t)n); }
void nfc_php_new_array(PV *v) { phprt_new_array(v); }
void nfc_php_array_push(PV *a, const PV *elt) { phprt_array_add(a, NULL, elt); }
long long nfc_php_array_len(const PV *a) { return arr(deref(a))->n; }
int nfc_php_array_is_list(const PV *a) {
  const PArr *p = arr(deref(a));
  for (int64_t i = 0; i < p->n; i++)
    if (p->keys[i].tag != PHP_LONG || p->keys[i].v != i) return 0;
  return 1;
}
void nfc_php_array_set(PV *a, const char *k, size_t n, const PV *elt) {
  PV key;
  memset(&key, 0, sizeof key);
  phprt_str(&key, k, (int64_t)n);
  phprt_array_add(a, &key, elt);
  phprt_release(&key);
}
void nfc_php_array_key(const PV *a, long long i, PV *out) { phprt_copy(out, &arr(deref(a))->keys[i]); }
void nfc_php_array_at(const PV *a, long long i, PV *out) { phprt_copy(out, deref(&arr(deref(a))->vals[i])); }
void *nfc_php_obj(const PV *v) { return obj(deref(v)); }
void nfc_php_set_obj(PV *v, void *o) { set_pobj(v, (PObj *)o); }
const char *nfc_php_class_name_of(const PV *v) { return obj(deref(v))->cls->name->s; }
