/* The runtime's own declarations, shared by phprt.c (values, arrays, operators, builtins) and phprt_obj.c (references,
 * classes and objects, exceptions, calls through values). Not seen by the IR. */
#ifndef NFCXX_PHPRT_INT_H
#define NFCXX_PHPRT_INT_H

#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>

#include "phprt.h"

/* A string: LEN bytes at S, followed by a NUL. S is normally right after the header; a string built by `.=` has its
 * bytes in a growable buffer (BUF) that later `.=` extend in place, each with a new header, while no other value holds
 * the string (SHARED, set when it is copied): the bytes of an older header stay as they were. */
typedef struct PBuf {
  int64_t used, cap;
  char data[];
} PBuf;
typedef struct PStr {
  int64_t len;
  char *s;
  PBuf *buf;
  int64_t shared;
} PStr;

typedef struct PArr {
  int64_t rc;         /* references; never decremented below the number of holders, so rc > 1 means "copy first" */
  int64_t n, cap;     /* entries in insertion order */
  PV *keys, *vals;    /* a key is a LONG or a STRING */
  int64_t next;       /* nNextFreeElement; INT64_MIN when no integer key was used */
  int64_t *hash;      /* open addressing: entry index, or -1 */
  int64_t hcap;       /* a power of two, at least 2 * cap */
  int64_t ipos;       /* the internal pointer (current, next, reset, end): an entry index */
  int64_t packed;     /* the keys are 0, 1, ..., n-1 in order: found by index, HASH unused (NULL until needed) */
} PArr;

typedef struct PRef {
  int64_t rc; /* holders */
  PV val;
} PRef;

/* A property of a class: in the class's table (inherited ones first), and in each object's PArr under KEY: its name,
 * or "\1Class\1name" for a private one that shadows an ancestor's private property of the same name (php keeps both). */
typedef struct PProp {
  PStr *name;
  PStr *key;
  int flags;            /* PHPM_* */
  const char *type;     /* the declared type's text, or NULL */
  PClass *decl;         /* the class that declares it */
  PV dflt;              /* UNDEF: none (a typed property starts uninitialized; an untyped one is null) */
  int has_default;
} PProp;

typedef struct PMethod {
  PStr *name;
  PFn fn;
  int flags;
  int64_t byref;
  PClass *decl;
  const char *refl;     /* its Reflection array (phprt_method_reflect), or NULL */
} PMethod;

struct PClass {
  PStr *name, *lname;
  PClass *parent;
  int flags;            /* PHPCLASS_* */
  PClass **ifaces;
  int nifaces;
  PProp *props;         /* instance properties */
  int nprops;
  PArr *methods;        /* lowercased name -> PHP_PTR to PMethod */
  PArr *consts;         /* name -> value (a PHP_REFERENCE until set: not yet evaluated) */
  PArr *const_flags;    /* name -> LONG flags */
  PArr *sprops;         /* name -> PHP_REFERENCE (a child shares its parent's box unless it declares its own) */
  PArr *sprop_flags;    /* name -> PHP_PTR to the declaring PProp */
  PArr *cases;          /* enum cases: name -> the case object */
  PMethod *ctor, *tostring, *invoke, *get, *set, *isset, *unset, *call, *callstatic, *dtor;
  int linked;
  int native;           /* a builtin class: 1 Closure, 2 Throwable kin */
  struct PTraitUse *uses; /* `use T` until the class is linked */
  const char *refl;     /* its Reflection array (phprt_class_reflect), or NULL: a builtin class */
  PFn init;             /* evaluates its constants and defaults (phprt_class_init), run once on first use */
  int init_state;       /* 0 not run, 1 running or done */
};
/* Runs the constant-expression initializers of C and of the classes it inherits from (phprt_class_init). */
void phprt_class_ensure(PClass *c);

/* A class's `use T { ... }`: the traits, and the insteadof / as adaptations (applied by phprt_class_end). */
typedef struct PTraitUse {
  PClass **traits;
  int ntraits;
  struct PTraitAdapt {
    PClass *trait;      /* NULL: the first trait that has the method */
    char *method;       /* lowercased */
    char *alias;        /* NULL: only the visibility changes; with EXCLUDE: unused */
    int flags;          /* PHPM_PUBLIC/PROTECTED/PRIVATE or 0 */
    int exclude;        /* T::m insteadof ...: TRAIT's m is left out */
  } *ad;
  int nad;
} PTraitUse;

struct PObj {
  PClass *cls;
  int64_t id;
  PArr *props;          /* name -> value, declared properties first; UNDEF: uninitialized */
  void *native;         /* Closure: PClosure */
  int destructed;       /* its __destruct has run */
};

void phprt_fiber_builtin(PV *r, PV *args, int nargs);

typedef struct PRes {
  int64_t id;
  const char *type; /* "stream", "stream" for a directory too; "Unknown" once closed */
  FILE *fp;
  void *dir;        /* a DIR * */
  int closed;
  int std;          /* STDIN/STDOUT/STDERR: fclose leaves the FILE open */
  int dir_kind;
  int pipe;         /* a pipe of proc_open: fread returns what one read(2) gives; EOF seen in eof */
  int eof;
  int sock;         /* a socket of stream_socket_client or fsockopen: reads as a pipe's; SO_RCVTIMEO is its timeout */
  int timed_out;    /* the last read of the socket ended on its timeout */
  int nonblock;     /* stream_set_blocking(false) */
} PRes;
static inline PRes *res_of(const PV *v) { return (PRes *)(intptr_t)v->v; }
PRes *phprt_new_res(PV *dst, FILE *fp, void *dir);

typedef struct PClosure {
  PFn fn;
  const char *name;     /* {closure} or the function's name (first-class callables) */
  int64_t byref;
  PArr *uses;           /* by position */
  PObj *self;           /* bound $this */
  PClass *scope, *called;
  int builtin;          /* -1, or the builtin the closure calls */
  int is_static;
  const char *info;     /* phprt_closure_new's INFO, or NULL */
} PClosure;

const char *fn_info(PFn fn);

/* errors (phprt_obj.c throws; the uncaught ones end the program) */
__attribute__((noreturn)) void phprt_throw_new(const char *cls, const char *msg);
__attribute__((noreturn, format(printf, 2, 3))) void fatalf(const char *kind, const char *fmt, ...);
__attribute__((format(printf, 1, 2))) void warnf(const char *fmt, ...);
__attribute__((format(printf, 1, 2))) void deprecatedf(const char *fmt, ...);
const char *called_in(void);
int array_access(PObj *o, const char *method, PV *ret, const PV *args, int n);
void *xalloc(size_t n);

/* values */
extern const PV phprt_null_value;
static inline PRef *ref_of(const PV *v) { return (PRef *)(intptr_t)v->v; }
/* The value a place holds: through a reference; UNDEF reads as null. */
static inline const PV *deref(const PV *v) {
  if (v->tag == PHP_REFERENCE) v = &ref_of(v)->val;
  return v->tag == PHP_UNDEF ? &phprt_null_value : v;
}
/* The place a write goes to: through a reference. */
static inline PV *W(PV *p) { return p->tag == PHP_REFERENCE ? &ref_of(p)->val : p; }
static inline double dbl(const PV *v) {
  double d;
  __builtin_memcpy(&d, &v->v, sizeof d);
  return d;
}
static inline PStr *str(const PV *v) { return (PStr *)(intptr_t)v->v; }
static inline PArr *arr(const PV *v) { return (PArr *)(intptr_t)v->v; }
static inline PObj *obj(const PV *v) { return (PObj *)(intptr_t)v->v; }
static inline void *ptr_of(const PV *v) { return (void *)(intptr_t)v->v; }
static inline void set_null(PV *d) { d->tag = PHP_NULL; d->pad = 0; d->v = 0; }
static inline void set_bool(PV *d, int b) { d->tag = b ? PHP_TRUE : PHP_FALSE; d->pad = 0; d->v = 0; }
static inline void set_long(PV *d, int64_t l) { d->tag = PHP_LONG; d->pad = 0; d->v = l; }
static inline void set_double(PV *d, double x) { d->tag = PHP_DOUBLE; d->pad = 0; __builtin_memcpy(&d->v, &x, sizeof x); }
static inline void set_pstr(PV *d, PStr *s) { d->tag = PHP_STRING; d->pad = 0; d->v = (int64_t)(intptr_t)s; }
static inline void set_parr(PV *d, PArr *a) { d->tag = PHP_ARRAY; d->pad = 0; d->v = (int64_t)(intptr_t)a; }
static inline void set_pobj(PV *d, PObj *o) { d->tag = PHP_OBJECT; d->pad = 0; d->v = (int64_t)(intptr_t)o; }
static inline void set_ptr(PV *d, void *p) { d->tag = PHP_PTR; d->pad = 0; d->v = (int64_t)(intptr_t)p; }
/* A copy of the value of V for a new holder (an array gains a holder). */
PV pv_copy(const PV *v);
const char *type_name(const PV *v);
PStr *new_str(const char *s, int64_t len);
PStr *cstr(const char *s);
PStr *to_str(const PV *v);
PStr *concat(const PStr *a, const PStr *b);
int64_t get_long(const PV *v);
double get_double(const PV *v);
int numeric_str(const char *s, int64_t len, int64_t *l, double *d, int *trailing);
void fmt_double(double d, int ndigit, int mode0, char *out);
int compare(const PV *a, const PV *b);
/* Weak or strict coercion of *X to the scalar PHPTYPE_* TYPE in place; 0 when it does not convert (X unchanged). */
int coerce_core(PV *x, int type, int strict);
int identical(const PV *a, const PV *b);
PStr *lower_str(const char *s, int64_t len);
/* trim(): the bytes of CHARS (NULL: whitespace and NUL) removed from the LEFT and RIGHT ends of S. */
PStr *trim_str(const PStr *s, const PV *chars, int left, int right);

/* arrays */
PArr *new_arr(int64_t cap);
int64_t arr_find(const PArr *a, const PV *k);
int64_t arr_insert(PArr *a, const PV *k);
void arr_remove(PArr *a, int64_t e);
PV *arr_lookup_w(PArr *a, const PV *k);
PV *arr_append(PArr *a);
PArr *arr_copy(const PArr *s);
PArr *separate(PV *c);
PV norm_key(const PV *k);
/* The entry of the string key S (NUL-terminated), or -1. */
int64_t arr_find_cstr(const PArr *a, const char *s);
PV *arr_set_cstr(PArr *a, const char *s);

/* printing */
typedef struct Buf {
  char *p;
  int64_t n, cap;
} Buf;
void buf_put(Buf *b, const char *s, int64_t n);
void buf_puts(Buf *b, const char *s);
void buf_pad(Buf *b, int n, char c);
PStr *buf_str(Buf *b);

/* objects (phprt_obj.c) */
PObj *new_obj(PClass *cls);
PClass *find_class(const char *name, int64_t len);
PClass *load_class(const char *name, int64_t len);
void phprt_class_alias(PClass *c, const char *alias);
PArr *phprt_all_classes(void);
void phprt_gen_traverse(PObj *o);
void noticef(const char *fmt, ...);
void phprt_init_std_streams(void);
void phprt_ob_end_all(void);
/* The end of the program: the active session is written (phprt_session.inc). */
void phprt_session_shutdown(void);
void phprt_register_shutdown(const PV *fn, PV *args, int nargs);
void phprt_shutdown_functions(void);
PArr *phprt_cur_symtab(void);
int instance_of_class(const PClass *c, const PClass *of);
PStr *obj_to_str(PObj *o);
/* The visible properties of O from SCOPE in order, as an array (foreach, (array), get_object_vars); MANGLE: PHP's
 * "\0*\0name" keys of an (array) cast. */
PArr *obj_props_array(PObj *o, PClass *scope, int mangle);
/* set_error_handler / set_exception_handler: 1 when the error is still to be printed; 1 when the handler ran */
int phprt_user_error(int level, const char *msg);
int phprt_user_exception(PObj *o);
/* The flags of property NAME of O (PHPM_*; 0 for a dynamic one) and its declared type, for printing. */
const PProp *obj_prop_info(PObj *o, const PStr *name);
int compare_objects(PObj *a, PObj *b);
/* Calls a resolved function with N arguments ARGS (values; a by-reference parameter gets a copy). */
void call_fn(PCall *c, PV *ret, PV *args, int nargs);
/* The builtin's name and argument counts (php_builtins.inc). */
int builtin_lookup(const char *lname);
int64_t builtin_byref(int id);
void builtin_call(int id, PV *ret, PV *args, int nargs);
const char *builtin_name(int id);
int phprt_reflect_builtin(int id, PV *r, PV *args, int nargs);
int phprt_ext_builtin(int id, PV *r, PV *args, int nargs);
void phprt_note_error(int level, const char *msg); /* for error_get_last */
extern const PClass *phprt_closure_class;

#endif /* NFCXX_PHPRT_INT_H */
