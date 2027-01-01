/* mruby.h over the mrbbc runtime (mrbrt): the names mruby's C API uses, for C++ written against mruby (the fork's
 * mruby-marshal). An mrb_value is an MV; the mrb_state is the runtime's (one per process). Only the subset that a converted
 * gem uses is here: each name is added when a file that includes this header needs it. */
#ifndef NFCX_MRUBY_COMPAT_H
#define NFCX_MRUBY_COMPAT_H

#include "mruby_types.h"
#ifndef __cplusplus
#include "mruby_c.h"
#else

/* the mruby version this layer follows (the fork's release); code that picks its types by version reads it */
#ifndef MRUBY_VERSION
#define MRUBY_VERSION "4.0.0"
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <string.h>
#include <stdlib.h>
#include "../mrbrt.h"

#ifdef NFCX_MRUBY_CXX_EXCEPTION
/* C++ exceptions (the host defines NFCX_MRUBY_CXX_EXCEPTION before it includes this header), as mruby's
 * MRB_USE_CXX_EXCEPTION: a raise in C++ code is a C++ throw, so the destructors of the C++ frames between it and its handler
 * run. The runtime raises with longjmp, which skips C++ frames (and, under a compiler whose exceptions keep a stack of
 * handlers, as EDG's C generator does, leaves that stack pointing at dead frames). So the layer keeps the two apart:
 *   - in C++ code (nfcx_runtime_zone 0: the host, and a C function of a method while it runs) every raise of the layer
 *     (mrb_raise, mrb_raisef, mrb_exc_raise, and the layer's own errors) throws nfcx_cxx_raise, which holds the exception
 *     object; mrb_funcall and mrb_yield run Ruby under the runtime's protection and throw what it raised; mrb_protect_error
 *     is a C++ try;
 *   - in the runtime's frames (zone 1: inside a protected call, where only C runs) a raise is the runtime's longjmp;
 *   - the method hook (nfcx_native_hook) is the border: it runs the C function in zone 0 inside a C++ try, and raises what
 *     came out of it with the runtime's raise once the C++ frames are gone (any other C++ exception is a RuntimeError).
 * A runtime function that raises by itself (mrbbc_*, not through the layer) still longjmps: C++ code does not call one
 * that can raise outside a protected call. */
inline int nfcx_runtime_zone = 0;
struct nfcx_cxx_raise {
  MV exc;  /* registered with the collector while the C++ exception is in flight */
  explicit nfcx_cxx_raise(MV e) : exc(e) { mrbbc_gc_register(&exc); }
  nfcx_cxx_raise(const nfcx_cxx_raise &o) : exc(o.exc) { mrbbc_gc_register(&exc); }
  nfcx_cxx_raise &operator=(const nfcx_cxx_raise &) = delete;
  ~nfcx_cxx_raise() { mrbbc_gc_unregister(&exc); }
};
/* the layer's raise of a class name and a message: a throw in C++ code, the runtime's raise in its frames (mruby_host.h) */
[[noreturn]] inline void nfcx_raise_cxx(const char *cls, const char *msg);
#define mrbbc_raise(cls, msg) nfcx_raise_cxx((cls), (msg))
#endif

/* The larger helpers are inline, not static inline: a program has one copy, not one in each unit that includes this. The
 * largest are also noinline and noclone, as a unit's own clone of one would be a copy again. */
#ifdef __cplusplus
extern "C" {
#endif

/* Symbols are ids (mrb_sym). The program's table (nfcx_presym_table.h) names the presym ids; other names are interned after
 * it, at run time. A runtime symbol (an MV of the mrbbc runtime) is made from a name and read back to one. */
#include "nfcx_presym_table.h"
inline char **nfcx_dyn_names = NULL;
inline size_t nfcx_dyn_n = 0, nfcx_dyn_cap = 0;
inline const char *nfcx_sym_name(mrb_sym s) {
  if (s > 0 && s <= NFCX_PRESYM_COUNT) return nfcx_presym_names[s];
  if (s > NFCX_PRESYM_COUNT && (size_t)(s - NFCX_PRESYM_COUNT - 1) < nfcx_dyn_n)
    return nfcx_dyn_names[s - NFCX_PRESYM_COUNT - 1];
  mrbbc_raise("RuntimeError", "an unknown symbol id");
  return NULL;
}
inline mrb_sym nfcx_intern(const char *name) {
  size_t i;
  for (i = 1; i <= NFCX_PRESYM_COUNT; i++)
    if (strcmp(nfcx_presym_names[i], name) == 0) return (mrb_sym)i;
  for (i = 0; i < nfcx_dyn_n; i++)
    if (strcmp(nfcx_dyn_names[i], name) == 0) return (mrb_sym)(NFCX_PRESYM_COUNT + 1 + i);
  if (nfcx_dyn_n == nfcx_dyn_cap) {
    size_t cap = nfcx_dyn_cap ? nfcx_dyn_cap * 2 : 64;
    char **p = (char **)realloc(nfcx_dyn_names, cap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    nfcx_dyn_names = p;
    nfcx_dyn_cap = cap;
  }
  nfcx_dyn_names[nfcx_dyn_n] = (char *)malloc(strlen(name) + 1);
  if (nfcx_dyn_names[nfcx_dyn_n] == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  strcpy(nfcx_dyn_names[nfcx_dyn_n], name);
  return (mrb_sym)(NFCX_PRESYM_COUNT + 1 + nfcx_dyn_n++);
}
/* an RObject for a value: the object mrb_obj_ptr and mrb_iv_get take (its value is the one it was made with) */
static inline RObject *nfcx_robject(MV v) {
  RObject *o = (RObject *)calloc(1, sizeof *o);
  o->v = v;
  return o;
}

#define MRB_GC_STATE_ROOT 0
#define MRB_GC_STATE_MARK 1
#define MRB_GC_STATE_SWEEP 2
static inline struct mrb_context *nfcx_context_none(void);

/* ---- values (nil, booleans, integers, symbols, strings, arrays, hashes) ---- */
/* The tag and the integer of a value the word holds itself (a small Integer, a Symbol, nil, a boolean), read in place: natives
 * ask at every argument, and a call costs more than the answer. A heap value's is the runtime's call. */
#ifdef MRBBC_WORD
static inline __attribute__((always_inline)) int nfcx_tag(const MV *v) {
  const MRBBC_WORD w = v->w;
  if (w & 1) return MRBBC_INT;
  if ((w & MRBBC_SYM_MASK) == 2) return MRBBC_SYM;
  if (w == MRBBC_W_NIL) return MRBBC_NIL;
  if (w == MRBBC_W_FALSE) return MRBBC_FALSE;
  if (w == MRBBC_W_TRUE) return MRBBC_TRUE;
  return (mrbbc_tag)(v);
}
static inline __attribute__((always_inline)) int nfcx_int_read(const MV *v, int64_t *out) {
  if (v->w & 1) {
    *out = (int64_t)((MRBBC_SWORD)v->w >> 1);
    return 1;
  }
  return (mrbbc_int_read)(v, out);
}
#define mrbbc_tag(v) nfcx_tag(v)
#define mrbbc_int_read(v, out) nfcx_int_read(v, out)
#endif
/* A value a runtime call wrote counted into a C local here, handed to native code: the arena's until the native method returns
 * or restores the arena (mrbbc_arena_keep: a root under the precise collector; nothing under the conservative one). */
static inline mrb_value nfcx_out(mrb_value v) {
  mrbbc_arena_keep(&v);
  return v;
}
static inline mrb_value mrb_nil_value(void) { mrb_value v; mrbbc_set_nil(&v); return v; }
static inline mrb_value mrb_true_value(void) { mrb_value v; mrbbc_set_bool(&v, 1); return v; }
static inline mrb_value mrb_false_value(void) { mrb_value v; mrbbc_set_bool(&v, 0); return v; }
static inline int mrb_nil_p(mrb_value v) { return mrbbc_tag(&v) == MRBBC_NIL; }
static inline int mrb_test(mrb_value v) { int t = mrbbc_tag(&v); return t != MRBBC_NIL && t != MRBBC_FALSE; }
static inline mrb_value mrb_fixnum_value(mrb_int i) { mrb_value v; mrbbc_int_new(&v, (long long)i); return nfcx_out(v); }
static inline mrb_int mrb_fixnum(mrb_value v) {
  int64_t i = 0;
  mrbbc_int_read(&v, &i);
#if defined(MRBBC_COMPAT_INT32) && MRBBC_COMPAT_INT32
  if (i < NFCX_MRB_INT_MIN || i > NFCX_MRB_INT_MAX) mrbbc_raise("RangeError", "integer out of range");
#endif
  return (mrb_int)i;
}
static inline mrb_value mrb_symbol_value(mrb_sym s) { mrb_value v; mrbbc_sym(&v, nfcx_sym_name(s)); return v; }
/* SYM_MEMO: the id of a runtime symbol, by its runtime index (the table only grows, so an index names one symbol for the
 * run). nfcx_intern compares every presym name, and natives convert the same few symbols over and over (Hash keys, fields). */
struct nfcx_sym_memo { long index; mrb_sym sym; };
/* (two entries a set: a native that takes two symbols of one set a frame would otherwise find neither) */
inline nfcx_sym_memo nfcx_sym_memos[32][2];
inline unsigned char nfcx_sym_memo_next[32];
inline mrb_sym mrb_symbol(mrb_value v) {
  long i = mrbbc_sym_index(&v);
  const unsigned set = (unsigned)((unsigned long)i * 2654435761ul >> 16) & 31;
  nfcx_sym_memo *m = nfcx_sym_memos[set];
  if (m[0].sym != 0 && m[0].index == i) return m[0].sym;
  if (m[1].sym != 0 && m[1].index == i) return m[1].sym;
  mrb_sym s = nfcx_intern(mrbbc_sym_name(i));
  m += nfcx_sym_memo_next[set];
  nfcx_sym_memo_next[set] ^= 1;
  m->index = i;
  m->sym = s;
  return s;
}
static inline int mrb_symbol_p(mrb_value v) { return mrbbc_tag(&v) == MRBBC_SYM; }
static inline const char *mrb_sym2name_len(mrb_state *mrb, mrb_sym s, mrb_int *len) {
  const char *n = nfcx_sym_name(s);
  (void)mrb;
  if (len) *len = (mrb_int)strlen(n);
  return n;
}
static inline mrb_sym mrb_intern_cstr(mrb_state *mrb, const char *name) { (void)mrb; return nfcx_intern(name); }
#define mrb_intern_lit(mrb, lit) mrb_intern_cstr((mrb), (lit))

/* the mruby type tag of a value: nil and false are MRB_TT_FALSE, true MRB_TT_TRUE */
static inline int mrb_type(mrb_value v) {
  switch (mrbbc_tag(&v)) {
    case MRBBC_NIL: case MRBBC_FALSE: return MRB_TT_FALSE;
    case MRBBC_TRUE: return MRB_TT_TRUE;
    case MRBBC_INT: return MRB_TT_INTEGER;
    case MRBBC_FLT: return MRB_TT_FLOAT;
    case MRBBC_STR: return MRB_TT_STRING;
    case MRBBC_ARY: return MRB_TT_ARRAY;
    case MRBBC_SYM: return MRB_TT_SYMBOL;
    case MRBBC_HASH: return MRB_TT_HASH;
    case MRBBC_OBJ: return MRB_TT_OBJECT;
    case MRBBC_CLS: return MRB_TT_CLASS;
    default: return MRB_TT_DATA;
  }
}

static inline mrb_value mrb_str_new(mrb_state *mrb, const char *p, mrb_int n) { mrb_value v; (void)mrb; mrbbc_str_new(&v, p, (long)n); return nfcx_out(v); }
/* writable: a runtime string is mutable storage, and a converted writer fills it in place */
static inline char *nfcx_rstring_ptr(mrb_value v) { const char *p = NULL; long n = 0; mrbbc_str_view(&v, &p, &n); return (char *)p; }
static inline mrb_int nfcx_rstring_len(mrb_value v) { const char *p = NULL; long n = 0; mrbbc_str_view(&v, &p, &n); return (mrb_int)n; }
#define RSTRING_PTR(v) nfcx_rstring_ptr(v)
#define RSTRING_LEN(v) nfcx_rstring_len(v)

static inline mrb_value mrb_ary_new_capa(mrb_state *mrb, mrb_int capa) { mrb_value v; (void)mrb; mrbbc_ary_new(&v, (long)capa); return nfcx_out(v); }
static inline mrb_value mrb_ary_new(mrb_state *mrb) { return mrb_ary_new_capa(mrb, 4); }
static inline void mrb_ary_push(mrb_state *mrb, mrb_value ary, mrb_value v) { (void)mrb; mrbbc_ary_push(&ary, &v); }
static inline mrb_value mrb_ary_ref(mrb_state *mrb, mrb_value ary, mrb_int i) { mrb_value v; (void)mrb; mrbbc_ary_elt(&v, &ary, (long)i); return nfcx_out(v); }
static inline mrb_int nfcx_ary_len(mrb_value ary) { return (mrb_int)mrbbc_ary_len(&ary); }
static inline const mrb_value *nfcx_ary_ptr(mrb_value ary) { const MV *items = NULL; long n = 0; mrbbc_ary_items(&ary, &items, &n); return items; }
#define RARRAY_LEN(v) nfcx_ary_len(v)
#define RARRAY_PTR(v) ((mrb_value *)nfcx_ary_ptr(v))

static inline mrb_value mrb_hash_new(mrb_state *mrb) { mrb_value v; (void)mrb; mrbbc_hash_new(&v, 4); return nfcx_out(v); }
static inline void mrb_hash_set(mrb_state *mrb, mrb_value h, mrb_value k, mrb_value v) { (void)mrb; mrbbc_hash_set(&h, &k, &v); }

#ifdef __cplusplus
}

/* ---- classes, state, instance variables, calls and errors (milestone 1: program classes and objects) ---- */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

/* the registry of RClass values, by name (one per name; a class's value is looked up when it is first needed) */
inline RClass *nfcx_classes = NULL;

inline RClass *nfcx_class_named(const char *name, int builtin) {
  RClass *c;
  size_t n = strlen(name);
  for (c = nfcx_classes; c != NULL; c = c->next) if (strcmp(c->name, name) == 0) return c;
  c = (RClass *)calloc(1, sizeof *c);
  c->name = (const char *)malloc(n + 1);
  memcpy((void *)c->name, name, n + 1);
  c->builtin = builtin;
  c->v = mrb_nil_value();
  c->tt = MRB_TT_CLASS;
  c->c = NULL;
  c->super = NULL;
  c->next = nfcx_classes;
  nfcx_classes = c;
  return c;
}

/* the RClass of a program class value (named by its own name, which mrbrt keeps) */
inline RClass *nfcx_class_of_value(MV v) {
  const char *name = mrbbc_class_name(&v);
  RClass *c = nfcx_class_named(name, 0);
  c->v = v;
  return c;
}

/* the interpreter state. Builtin classes are RClass values with no program value. */
static inline void nfcx_native_install(mrb_state *M);  /* mruby_native.h: the hook that runs native methods */
static inline void nfcx_state_init(mrb_state *M) {
  M->object_class = nfcx_class_named("Object", 1);
  M->string_class = nfcx_class_named("String", 1);
  M->array_class = nfcx_class_named("Array", 1);
  M->hash_class = nfcx_class_named("Hash", 1);
  M->integer_class = nfcx_class_named("Integer", 1);
  M->symbol_class = nfcx_class_named("Symbol", 1);
  M->nil_class = nfcx_class_named("NilClass", 1);
  M->true_class = nfcx_class_named("TrueClass", 1);
  M->false_class = nfcx_class_named("FalseClass", 1);
  M->eStandardError_class = nfcx_class_named("StandardError", 1);
  M->c = nfcx_context_none();
  nfcx_native_install(M);
}

/* the value of a class: a program class is looked up once (a missing one raises NameError, as mrbbc_getconst does) */
static inline mrb_value mrb_obj_value(RClass *c) {
  /* a program class is looked up; a name the program does not define (a host module such as Marshal) has no program value */
  if (mrbbc_tag(&c->v) == MRBBC_NIL && !c->builtin && mrbbc_const_defined(c->name)) mrbbc_getconst(&c->v, c->name);
  /* Object too, as mrb_obj_alloc has it: a host's mrb_const_get(M, mrb_obj_value(M->object_class), ...) */
  if (mrbbc_tag(&c->v) == MRBBC_NIL && c->builtin && strcmp(c->name, "Object") == 0) mrbbc_object_class(&c->v);
  return c->v;
}
static inline mrb_value mrb_obj_value(RBasic *o) { return o->v; }
static inline mrb_value mrb_obj_value(RObject *o) { return o->v; }

/* a class by name: its RClass (the value is looked up when it is used) */
static inline RClass *mrb_class_get(mrb_state *M, const char *name) { (void)M; return nfcx_class_named(name, 0); }
static inline RClass *mrb_class_get(mrb_state *M, const char *name, int) { return mrb_class_get(M, name); }
static inline RClass *mrb_module_get(mrb_state *M, const char *name) { return mrb_class_get(M, name); }

/* the class of a value: a program object's class, or the builtin class of a core value */
inline RClass *mrb_class(mrb_state *M, mrb_value v) {
  mrb_value c;
  switch (mrb_type(v)) {
    case MRB_TT_STRING: return M->string_class;
    case MRB_TT_ARRAY: return M->array_class;
    case MRB_TT_HASH: return M->hash_class;
    case MRB_TT_INTEGER: return M->integer_class;
    case MRB_TT_SYMBOL: return M->symbol_class;
    case MRB_TT_TRUE: return M->true_class;
    case MRB_TT_FALSE: return mrb_nil_p(v) ? M->nil_class : M->false_class;
    default: break;
  }
  mrbbc_obj_class(&c, &v);
  if (mrb_nil_p(c)) return M->object_class;
  return nfcx_class_of_value(c);
}
static inline RClass *mrb_obj_class(mrb_state *M, mrb_value v) { return mrb_class(M, v); }
static inline RClass *mrb_class_real(RClass *c) { return c; }

/* instance variables: an object's ivars by symbol */
/* an instance variable by name: a slot of C data when the object's data type describes it (mruby_native.h), else the
 * object's own variable */
static inline mrb_value nfcx_iv_get(mrb_state *M, mrb_value obj, const char *name);
static inline void nfcx_iv_set(mrb_state *M, mrb_value obj, const char *name, mrb_value v);
static inline mrb_value mrb_iv_get(mrb_state *M, mrb_value obj, mrb_sym sym);
static inline void mrb_iv_set(mrb_state *M, mrb_value obj, mrb_sym sym, mrb_value v);

/* an object of class c (the type is mruby's MRB_TT_OBJECT) */
inline RObject *mrb_obj_alloc(mrb_state *M, int type, RClass *c) {
  RObject *o = (RObject *)calloc(1, sizeof *o);
  mrb_value cls = mrb_obj_value(c);
  if (mrbbc_tag(&cls) == MRBBC_NIL && c && c->builtin) {
    if (strcmp(c->name, "Object") == 0) mrbbc_object_class(&cls);
    else if (mrbbc_const_defined(c->name)) mrbbc_getconst(&cls, c->name);
  }
  (void)M; (void)type;
  mrbbc_alloc(&o->v, &cls);
  mrbbc_arena_keep(&o->v);  /* (o is malloc's: the arena holds the object for the native code) */
  return o;
}

static inline mrb_value mrbbc_responds_value(mrb_value recv, const char *name) {
  return mrbbc_responds(&recv, name) ? mrb_true_value() : mrb_false_value();
}

/* builtin methods (milestone 2): the methods the converted C++ calls on core values and program objects. A method that is not
 * here is NoMethodError. Floats are not in mrbrt, so there are no float methods. */
static inline int nfcx_cmp(mrb_value a, mrb_value b) {
  if (mrb_type(a) == MRB_TT_INTEGER && mrb_type(b) == MRB_TT_INTEGER) {
    mrb_int x = mrb_fixnum(a), y = mrb_fixnum(b);
    return x < y ? -1 : x > y;
  }
  if (mrb_type(a) == MRB_TT_SYMBOL && mrb_type(b) == MRB_TT_SYMBOL)
    return strcmp(nfcx_sym_name(mrb_symbol(a)), nfcx_sym_name(mrb_symbol(b)));
  if (mrb_type(a) == MRB_TT_STRING && mrb_type(b) == MRB_TT_STRING) {
    mrb_int n = RSTRING_LEN(a) < RSTRING_LEN(b) ? RSTRING_LEN(a) : RSTRING_LEN(b);
    int c = memcmp(RSTRING_PTR(a), RSTRING_PTR(b), (size_t)n);
    if (c != 0) return c < 0 ? -1 : 1;
    return RSTRING_LEN(a) < RSTRING_LEN(b) ? -1 : RSTRING_LEN(a) > RSTRING_LEN(b);
  }
  return 0;
}

static inline void nfcx_sort_values(mrb_value *v, mrb_int n) {
  /* insertion sort: arrays here are short (a class's instance variables, a dump's symbols) and it is stable */
  for (mrb_int i = 1; i < n; i++) {
    mrb_value x = v[i];
    mrb_int j = i - 1;
    while (j >= 0 && nfcx_cmp(v[j], x) > 0) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
}

/* the builtin of recv named name, when this layer has it: true and the result in *out */
static inline bool nfcx_builtin(mrb_state *M, mrb_value recv, const char *name, mrb_int argc, const mrb_value *argv, mrb_value *out) {
  int t = mrb_type(recv);
  if (strcmp(name, "class") == 0) {
    if (t == MRB_TT_OBJECT) { mrbbc_obj_class(out, &recv); return true; }
    return false;
  }
  /* a core value has no instance variables in this layer (its class has none either): an empty list */
  if (strcmp(name, "instance_variables") == 0 && t != MRB_TT_OBJECT) {
    *out = mrb_ary_new_capa(M, 1);
    return true;
  }
  if (strcmp(name, "respond_to?") == 0 && argc == 1 && mrb_symbol_p(argv[0])) {
    *out = mrbbc_responds_value(recv, nfcx_sym_name(mrb_symbol(argv[0])));
    return true;
  }
  /* dup and clone (mrb_obj_dup): the runtime's, which runs initialize_copy */
  if (argc == 0 && (strcmp(name, "dup") == 0 || strcmp(name, "clone") == 0)) {
    mrbbc_send0(out, &recv, strcmp(name, "dup") == 0 ? MRBBC_M_DUP : MRBBC_M_CLONE);
    return true;
  }
  /* Class#allocate (mruby-marshal's load of a marshal_load class): an instance with no initialize run */
  if (argc == 0 && t == MRB_TT_CLASS && strcmp(name, "allocate") == 0) {
    mrbbc_alloc(out, &recv);
    return true;
  }
  /* to_s and inspect of nil, true, false, an Integer or a Float: the runtime's (mrb_obj_as_string of a number) */
  if (argc == 0 && (t == MRB_TT_FALSE || t == MRB_TT_TRUE || t == MRB_TT_INTEGER || t == MRB_TT_FLOAT) &&
      (strcmp(name, "to_s") == 0 || strcmp(name, "inspect") == 0)) {
    mrbbc_send0(out, &recv, strcmp(name, "to_s") == 0 ? MRBBC_M_TO_S : MRBBC_M_INSPECT);
    return true;
  }
  switch (t) {
    case MRB_TT_ARRAY:
      if (strcmp(name, "size") == 0 || strcmp(name, "length") == 0) { *out = mrb_fixnum_value(nfcx_ary_len(recv)); return true; }
      if (strcmp(name, "sort!") == 0) {
        mrb_int n = nfcx_ary_len(recv), i;
        mrb_value *tmp = (mrb_value *)malloc(sizeof(mrb_value) * (size_t)(n > 0 ? n : 1));
        for (i = 0; i < n; i++) tmp[i] = mrb_ary_ref(M, recv, i);
        nfcx_sort_values(tmp, n);
        for (i = 0; i < n; i++) mrbbc_ary_set(&recv, (long)i, &tmp[i]);
        free(tmp);
        *out = recv;
        return true;
      }
      return false;
    case MRB_TT_HASH:
      if (strcmp(name, "size") == 0 || strcmp(name, "length") == 0) { *out = mrb_fixnum_value((mrb_int)mrbbc_hash_size(&recv)); return true; }
      if (strcmp(name, "keys") == 0) {
        long n = mrbbc_hash_size(&recv), i;
        mrb_value keys = mrb_ary_new_capa(M, n > 0 ? n : 1);
        for (i = 0; i < n; i++) { mrb_value k; mrbbc_hash_key(&k, &recv, i); mrb_ary_push(M, keys, nfcx_out(k)); }
        *out = keys;
        return true;
      }
      return false;
    case MRB_TT_STRING:
      if (strcmp(name, "size") == 0 || strcmp(name, "length") == 0 || strcmp(name, "bytesize") == 0) {
        *out = mrb_fixnum_value(RSTRING_LEN(recv));
        return true;
      }
      if (strcmp(name, "to_s") == 0 || strcmp(name, "to_str") == 0) { *out = recv; return true; }
      return false;
    case MRB_TT_SYMBOL:
      if (strcmp(name, "to_s") == 0 || strcmp(name, "name") == 0) {
        const char *s = nfcx_sym_name(mrb_symbol(recv));
        *out = mrb_str_new(M, s, (mrb_int)strlen(s));
        return true;
      }
      if (strcmp(name, "to_sym") == 0) { *out = recv; return true; }
      return false;
    case MRB_TT_OBJECT:
      if (strcmp(name, "instance_variables") == 0) {
        long n = mrbbc_ivar_count(&recv), i;
        mrb_value list = mrb_ary_new_capa(M, n > 0 ? n : 1);
        for (i = 0; i < n; i++) {
          mrb_value sym;
          mrbbc_sym(&sym, mrbbc_ivar_name(&recv, i));
          mrb_ary_push(M, list, sym);
        }
        *out = list;
        return true;
      }
      return false;
    case MRB_TT_CLASS:
      if (strcmp(name, "name") == 0 || strcmp(name, "to_s") == 0) {
        const char *s = mrbbc_class_name(&recv);
        *out = mrb_str_new(M, s, (mrb_int)strlen(s));
        return true;
      }
      return false;
    default:
      return false;
  }
}

/* GC protection: the runtime's collector scans its own frames, so a value held in C needs no registration here */
static inline void mrb_gc_protect(mrb_state *M, mrb_value v) { (void)M; (void)v; }

/* ---- helpers for the rest of milestone 2 (strings, hashes, types, pointers, constants) ---- */
#define MRB_TT_ICLASS 100
#define MRB_TT_FIXNUM MRB_TT_INTEGER
#define MRB_INT_MAX NFCX_MRB_INT_MAX
#define MRB_INT_MIN NFCX_MRB_INT_MIN
static inline int mrb_string_p(mrb_value v) { return mrb_type(v) == MRB_TT_STRING; }
static inline int mrb_fixnum_p(mrb_value v) { return mrb_type(v) == MRB_TT_INTEGER; }
static inline mrb_sym mrb_intern(mrb_state *M, const char *s, size_t len) {
  char *buf = (char *)malloc(len + 1);
  mrb_sym sym;
  memcpy(buf, s, len);
  buf[len] = 0;
  sym = mrb_intern_cstr(M, buf);
  free(buf);
  return sym;
}
static inline mrb_sym mrb_intern_str(mrb_state *M, mrb_value str) { return mrb_intern(M, RSTRING_PTR(str), (size_t)RSTRING_LEN(str)); }
static inline mrb_value mrb_obj_iv_get(mrb_state *M, mrb_value obj, mrb_sym sym) { return mrb_iv_get(M, obj, sym); }
static inline mrb_value mrb_iv_get(mrb_state *M, RObject *obj, mrb_sym sym) { return mrb_iv_get(M, obj->v, sym); }
static inline mrb_value mrb_obj_iv_get(mrb_state *M, RObject *obj, mrb_sym sym) { return mrb_iv_get(M, obj->v, sym); }
static inline mrb_value mrb_obj_value(const RObject *o) { return o->v; }
static inline int mrb_obj_respond_to_sym(mrb_state *M, mrb_value obj, mrb_sym sym) { (void)M; return mrbbc_responds(&obj, nfcx_sym_name(sym)); }
/* whether c's instances have the method: a program or native method of c or an ancestor, of any visibility (mruby's
 * answer: method_defined?'s or private_method_defined?'s); a builtin class has Object's only */
static inline int mrb_obj_respond_to(mrb_state *M, RClass *c, mrb_sym sym) {
  mrb_value cv, name, ans;
  (void)M;
  if (c == NULL) return 0;
  cv = mrb_obj_value(c);
  if (mrbbc_tag(&cv) != MRBBC_CLS) return 0;
  mrbbc_sym(&name, nfcx_sym_name(sym));
  mrbbc_mod_query(&ans, &cv, &name, 1, &name, MRBBC_S_METHOD_DEFINED);
  if (mrbbc_tag(&ans) != MRBBC_TRUE) mrbbc_mod_query(&ans, &cv, &name, 1, &name, MRBBC_S_PRIVATE_METHOD_DEFINED);
  return mrbbc_tag(&ans) == MRBBC_TRUE;
}
static inline mrb_value mrb_class_path(mrb_state *M, RClass *c) { return mrb_str_new(M, c->name, (mrb_int)strlen(c->name)); }
static inline void mrb_check_type(mrb_state *M, mrb_value v, int t) {
  if (mrb_type(v) != t) mrbbc_raise("TypeError", "wrong argument type");
  (void)M;
}
/* pointers: a C pointer mrb_cptr_value made (an Integer) as that pointer, else the object's identity as a pointer (the
 * runtime's objects are not mruby structs) */
static inline void *mrb_cptr(mrb_value v) {
  if (mrbbc_tag(&v) == MRBBC_INT) return (void *)(intptr_t)mrbbc_int_require(&v);
  return (void *)(uintptr_t)mrbbc_obj_identity(&v);
}
static inline RBasic *mrb_basic_ptr(mrb_value v) { RBasic *b = (RBasic *)calloc(1, sizeof *b); b->v = v; b->c = mrb_class(NULL, v); return b; }
static inline RObject *mrb_obj_ptr(mrb_value v) { return nfcx_robject(v); }
static inline RClass *mrb_class_ptr(mrb_value v) { return nfcx_class_of_value(v); }
static inline const char *mrb_class_name(mrb_state *M, RClass *c) { (void)M; return c->name; }
static inline int mrb_obj_is_kind_of(mrb_state *M, mrb_value v, RClass *c) {
  RClass *k = mrb_class(M, v);
  mrb_value cv, r;
  if (k == c || strcmp(k->name, c->name) == 0) return 1;
  /* a superclass or an included module: the runtime's is_a? with the class as a value (a core class by its constant) */
  if (mrbbc_tag(&v) != MRBBC_OBJ) return 0;
  cv = mrb_obj_value(c);
  if (mrbbc_tag(&cv) != MRBBC_CLS && c->builtin && mrbbc_const_defined(c->name)) mrbbc_getconst(&cv, c->name);
  if (mrbbc_tag(&cv) != MRBBC_CLS) return 0;
  mrbbc_reflect(&r, &v, &cv, MRBBC_R_IS_A);
  return mrb_test(r);
}
/* mruby's mrb_ary_set: an index past the end extends the array with nil first */
static inline void mrb_ary_set(mrb_state *M, mrb_value ary, mrb_int i, mrb_value v) {
  mrb_int len = nfcx_ary_len(ary);
  while (len < i) { mrb_ary_push(M, ary, mrb_nil_value()); len++; }
  if (i == len) mrb_ary_push(M, ary, v);
  else mrbbc_ary_set(&ary, (long)i, &v);
}
/* module and constant definitions belong to a gem's init, which this layer does not run: they name the class and do nothing */
/* host constants (a gem's own constants, such as Marshal::MAJOR_VERSION): kept by name in one table. The table has no module
 * namespace yet: two constants of the same name in different modules collide. */
struct nfcx_host_const { const char *name; MV v; };
inline struct nfcx_host_const nfcx_host_table[64];
inline int nfcx_host_count = 0;
static inline int nfcx_host_const_find(const char *name, MV *out) {
  int i;
  for (i = 0; i < nfcx_host_count; i++) {
    if (strcmp(nfcx_host_table[i].name, name) == 0) { *out = nfcx_host_table[i].v; return 1; }
  }
  return 0;
}
static inline void mrb_define_const(mrb_state *M, RClass *c, const char *name, mrb_value v) {
  int i;
  (void)M;
  /* a class or module the program or a gem makes holds the constant; Object's constants are top-level ones; any other name
   * (a host constant without a class here) goes to the table below */
  if (c != NULL) {
    mrb_value cv = mrb_obj_value(c);
    if (mrbbc_tag(&cv) == MRBBC_CLS) { mrbbc_setconst(&cv, name, &v); return; }
    if (c == M->object_class) { mrbbc_setconst_object(name, &v); return; }
  }
  for (i = 0; i < nfcx_host_count; i++) {
    if (strcmp(nfcx_host_table[i].name, name) == 0) { nfcx_host_table[i].v = v; return; }
  }
  if (nfcx_host_count >= 64) mrbbc_raise("RuntimeError", "too many host constants in the compatibility layer");
  nfcx_host_table[nfcx_host_count].name = name;
  nfcx_host_table[nfcx_host_count].v = v;
  nfcx_host_count++;
}
/* constants and class variables: program constants by name (a class variable of a module is a constant here). mruby keeps
 * both in the class's one table, so a gem may read with mrb_cv_get what it defined with mrb_define_const on the same module
 * (mruby-marshal's Marshal::MAJOR_VERSION): a class or module receiver reads its own constants first. */
static inline mrb_value mrb_cv_get(mrb_state *M, mrb_value mod, mrb_sym sym) {
  mrb_value v;
  (void)M;
  if (nfcx_host_const_find(nfcx_sym_name(sym), &v)) return v;
  if (mrbbc_tag(&mod) == MRBBC_CLS) { mrbbc_getmcnst(&v, &mod, nfcx_sym_name(sym)); return nfcx_out(v); }
  mrbbc_getconst(&v, nfcx_sym_name(sym));
  return nfcx_out(v);
}
static inline int mrb_cv_defined(mrb_state *M, mrb_value mod, mrb_sym sym) {
  mrb_value v;
  (void)M;
  /* in mod, as mruby-marshal walks a class path (RPG, then System in it) */
  return nfcx_host_const_find(nfcx_sym_name(sym), &v) || mrbbc_const_defined_at(&mod, nfcx_sym_name(sym));
}
static inline int mrb_class_defined(mrb_state *M, const char *name) { (void)M; return mrbbc_const_defined(name); }
/* hashes: new, keys, and the value of a key (equal keys by value: integers, strings, symbols, nil, booleans) */
static inline mrb_value mrb_hash_new_capa(mrb_state *M, mrb_int capa) { mrb_value v; (void)M; mrbbc_hash_new(&v, (long)capa); return nfcx_out(v); }
static inline mrb_value mrb_hash_keys(mrb_state *M, mrb_value h) {
  long n = mrbbc_hash_size(&h), i;
  mrb_value keys = mrb_ary_new_capa(M, n > 0 ? n : 1);
  for (i = 0; i < n; i++) { mrb_value k; mrbbc_hash_key(&k, &h, i); mrb_ary_push(M, keys, nfcx_out(k)); }
  return keys;
}
static inline int nfcx_eq(mrb_value a, mrb_value b) {
  if (mrb_type(a) != mrb_type(b)) return 0;
  switch (mrb_type(a)) {
    case MRB_TT_INTEGER: return mrb_fixnum(a) == mrb_fixnum(b);
    case MRB_TT_SYMBOL: return mrb_symbol(a) == mrb_symbol(b);
    case MRB_TT_STRING: return RSTRING_LEN(a) == RSTRING_LEN(b) && memcmp(RSTRING_PTR(a), RSTRING_PTR(b), (size_t)RSTRING_LEN(a)) == 0;
    case MRB_TT_FALSE: case MRB_TT_TRUE: return mrb_nil_p(a) == mrb_nil_p(b);
    default: return mrb_cptr(a) == mrb_cptr(b);
  }
}
static inline mrb_value mrb_hash_get(mrb_state *M, mrb_value h, mrb_value key) {
  long n = mrbbc_hash_size(&h), i;
  (void)M;
  for (i = 0; i < n; i++) {
    mrb_value k;
    mrbbc_hash_key(&k, &h, i);
    nfcx_out(k);
    if (nfcx_eq(k, key)) { mrb_value v; mrbbc_hash_val(&v, &h, i); return nfcx_out(v); }
  }
  return mrb_nil_value();
}
/* floats are not in mrbrt: these exist so the code compiles, and raise when they run */
/* a Float: the runtime's boxed double (its bits are the value's) */
static inline mrb_value mrb_float_value(mrb_state *M, double d) {
  mrb_value v;
  long long bits;
  (void)M;
  memcpy(&bits, &d, sizeof bits);
  mrbbc_flt_new(&v, bits);
  return nfcx_out(v);
}
static inline double nfcx_float_of(mrb_value v) {
  long long bits = mrbbc_flt_bits(&v);
  double d;
  memcpy(&d, &bits, sizeof d);
  return d;
}
/* mrb_float is the Float type (typedef below) and, followed by a parenthesis, the value of a Float */
#define mrb_float(v) nfcx_float_of(v)
/* a Bignum of the 64-bit range: mrbrt integers are exact to 64 bits, so the value is an Integer (the reader's bignum case) */
static inline mrb_value mrb_bint_new_int64(mrb_state *M, int64_t i) { return mrb_fixnum_value((mrb_int)i); (void)M; }
/* the argument parser and string builders are not here yet: they raise when called */
/* the argument parser: the module functions that take arguments are not run through it yet, so this raises */
static inline void mrb_str_buf_cat(mrb_state *M, mrb_value s, const char *p, size_t n) { (void)M; mrbbc_str_append(&s, p, (long)n); }
static inline void mrb_str_resize(mrb_state *M, mrb_value s, mrb_int n) { (void)M; mrbbc_str_resize(&s, (long)n); }

/* calls: a program method of a program object is run through the runtime's dispatch (mrbbc_find_send gives its number,
 * mrbbc_user_call runs it). A method the program does not define is NoMethodError for now: builtin dispatch is milestone 2. */
/* The host's call of a name neither the program nor nfcx_builtin has (mruby_host.h; an nfcast-rb World runs the runtime's
 * builtin of the name): true with the result in *out. NULL (the default) keeps NoMethodError. */
typedef bool (*nfcx_funcall_hook_fn)(mrb_state *M, mrb_value recv, const char *name, mrb_int argc, const mrb_value *argv,
                                     mrb_value blk, mrb_value *out);
inline nfcx_funcall_hook_fn nfcx_funcall_hook = NULL;
/* a call with a block (blk: a block value, or a Symbol as &:name gives, or nil for none) */
static inline mrb_value nfcx_funcall_raw(mrb_state *M, mrb_value recv, mrb_sym sym, mrb_int argc, const mrb_value *argv, mrb_value blk) {
  const char *name = nfcx_sym_name(sym);
  mrb_value ret, small[16];
  mrb_value *vec = argc < 16 ? small : (mrb_value *)malloc(sizeof(mrb_value) * (size_t)(argc + 1));
  int id;
  vec[0] = recv;
  for (mrb_int i = 0; i < argc; i++) vec[i + 1] = argv[i];
  /* send's lookup, as mruby's funcall: visibility is not checked (initialize is private, and a C caller may call it) */
  id = mrbbc_find_any(&recv, name, (long)argc, 0);
  if (id < 0) {
    mrb_value out;
    if (vec != small) free(vec);
    if (nfcx_builtin(M, recv, name, argc, argv, &out)) return out;
    /* mruby's Object#initialize takes no arguments and does nothing */
    if (strcmp(name, "initialize") == 0 && argc == 0) return mrb_nil_value();
    if (nfcx_funcall_hook != NULL && nfcx_funcall_hook(M, recv, name, argc, argv, blk, &out)) return out;
    mrbbc_no_method(&recv, name);
  }
  mrbbc_user_call(id, &ret, vec, &blk, (long)argc);
  if (vec != small) free(vec);
  return nfcx_out(ret);
}
#ifdef NFCX_MRUBY_CXX_EXCEPTION
/* the exception object of an error the runtime's protection caught (below) */
static inline mrb_value nfcx_error_object(mrb_state *M, MrbbcCallError *err);
/* the error of a protected call, raised on: thrown in C++ code, raised again in the runtime's frames */
[[noreturn]] static inline void nfcx_raise_error(mrb_state *M, MrbbcCallError *err) {
  if (nfcx_runtime_zone) mrbbc_reraise(err);
  throw nfcx_cxx_raise(nfcx_error_object(M, err));
}
struct nfcx_funcall_job {
  mrb_state *M;
  mrb_value recv;
  mrb_sym sym;
  mrb_int argc;
  const mrb_value *argv;
  mrb_value blk, ret;
};
static inline void nfcx_funcall_body(void *p) {
  struct nfcx_funcall_job *j = (struct nfcx_funcall_job *)p;
  j->ret = nfcx_funcall_raw(j->M, j->recv, j->sym, j->argc, j->argv, j->blk);
}
/* the call, protected: a raise inside it comes out as a C++ throw (in C++ code) */
static inline mrb_value mrb_funcall_with_block(mrb_state *M, mrb_value recv, mrb_sym sym, mrb_int argc, const mrb_value *argv, mrb_value blk) {
  struct nfcx_funcall_job j = {M, recv, sym, argc, argv, blk, mrb_nil_value()};
  MrbbcCallError err;
  int saved = nfcx_runtime_zone, ok;
  memset(&err, 0, sizeof err);
  nfcx_runtime_zone = 1;
  ok = mrbbc_protect(nfcx_funcall_body, &j, &err);
  nfcx_runtime_zone = saved;
  if (!ok) nfcx_raise_error(M, &err);
  return j.ret;
}
#else
static inline mrb_value mrb_funcall_with_block(mrb_state *M, mrb_value recv, mrb_sym sym, mrb_int argc, const mrb_value *argv, mrb_value blk) {
  return nfcx_funcall_raw(M, recv, sym, argc, argv, blk);
}
#endif
__attribute__((noinline, noclone)) inline mrb_value mrb_funcall_argv(mrb_state *M, mrb_value recv, mrb_sym sym, mrb_int argc, const mrb_value *argv) {
  return mrb_funcall_with_block(M, recv, sym, argc, argv, mrb_nil_value());
}
inline mrb_value mrb_funcall(mrb_state *M, mrb_value recv, const char *name, mrb_int argc, ...) {
  mrb_value args[16];
  va_list ap;
  mrb_int i;
  if (argc > 16) mrbbc_raise("ArgumentError", "too many arguments for the compatibility layer");
  va_start(ap, argc);
  for (i = 0; i < argc; i++) args[i] = va_arg(ap, mrb_value);
  va_end(ap);
  return mrb_funcall_argv(M, recv, mrb_intern_cstr(M, name), argc, args);
}

/* errors: the class is named, so the runtime raises it by that name (mrbbc_raise) */
[[noreturn]] static inline void mrb_raise(mrb_state *M, RClass *c, const char *msg) { (void)M; mrbbc_raise(c->name, msg); }
[[noreturn]] __attribute__((noinline, noclone)) inline void nfcx_raisef_impl(mrb_state *M, RClass *c, const char *fmt, va_list ap) {
  char buf[512];
  size_t k = 0;
  (void)M;
  for (const char *f = fmt; *f && k < sizeof buf - 1; f++) {
    if (*f != '%') { buf[k++] = *f; continue; }
    f++;
    if (*f == 'C') {
      RClass *cls = va_arg(ap, RClass *);
      const char *t = cls != NULL ? cls->name : "?";
      while (*t && k < sizeof buf - 1) buf[k++] = *t++;
    } else if (*f == 'S') {
      mrb_value v = va_arg(ap, mrb_value);
      char tmp[64];
      const char *t = "?";
      if (mrb_type(v) == MRB_TT_STRING) t = RSTRING_PTR(v);
      else if (mrb_type(v) == MRB_TT_INTEGER) { snprintf(tmp, sizeof tmp, "%lld", (long long)mrb_fixnum(v)); t = tmp; }
      else if (mrb_type(v) == MRB_TT_SYMBOL) t = nfcx_sym_name(mrb_symbol(v));
      while (*t && k < sizeof buf - 1) buf[k++] = *t++;
    } else if (*f == 's') {
      const char *t = va_arg(ap, const char *);
      while (*t && k < sizeof buf - 1) buf[k++] = *t++;
    } else if (*f == 'd') {
      k += (size_t)snprintf(buf + k, sizeof buf - k, "%d", va_arg(ap, int));
    } else if (*f == 'l' && f[1] == 'd') {
      f++;
      k += (size_t)snprintf(buf + k, sizeof buf - k, "%ld", va_arg(ap, long));
    } else if (*f == '%') {
      buf[k++] = '%';
    }
  }
  buf[k] = 0;
  mrbbc_raise(c->name, buf);
}
[[noreturn]] static inline void mrb_raisef(mrb_state *M, RClass *c, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  nfcx_raisef_impl(M, c, fmt, ap);
  va_end(ap);
}

/* GC arena (mrbbc_arena_keep: a counting runtime releases what the native was given since the save) and assertions */
static inline int mrb_gc_arena_save(mrb_state *M) { (void)M; return (int)mrbbc_arena_save(); }
static inline void mrb_gc_arena_restore(mrb_state *M, int idx) { (void)M; mrbbc_arena_restore(idx); }
#define mrb_assert(x) ((void)0)

/* identity */
static inline int mrb_obj_equal(mrb_state *M, mrb_value a, mrb_value b) { (void)M; return memcmp(&a, &b, sizeof a) == 0; }
static inline int mrb_obj_eq(mrb_state *M, mrb_value a, mrb_value b) { return mrb_obj_equal(M, a, b); }
static inline mrb_int mrb_obj_id(mrb_value v) { return (mrb_int)(intptr_t)mrbbc_obj_identity(&v); }

/* native mrbgems: method registration, mrb_get_args, yield, C data (see mruby_native.h) */
#include "mruby_native.h"

typedef mrb_value mrb_protect_error_func(mrb_state *mrb, void *userdata);
struct nfcx_protect_ctx {
  mrb_state *mrb;
  mrb_protect_error_func *body;
  void *userdata;
  mrb_value result;
};
static inline void nfcx_protect_trampoline(void *p) {
  struct nfcx_protect_ctx *ctx = (struct nfcx_protect_ctx *)p;
  ctx->result = ctx->body(ctx->mrb, ctx->userdata);
}
/* the exception object of an error the runtime caught: its own object, else an object of its class with its message */
static inline mrb_value nfcx_error_object(mrb_state *mrb, MrbbcCallError *errp) {
  MrbbcCallError &err = *errp;
  if (!mrb_nil_p(err.exception)) return err.exception;
  /* the object a rescue of the error gives (its class's, with its message), when the runtime has the class */
  {
    mrb_value obj;
    mrbbc_rescue_class(&obj, &err);
    if (mrbbc_tag(&obj) == MRBBC_OBJ) return nfcx_out(obj);
  }
  mrb_value msg = mrb_str_new_cstr(mrb, err.message);
  const char *kname = err.kind[0] ? err.kind : "RuntimeError";
  RClass *k = mrb_class_defined(mrb, kname) ? mrb_class_get(mrb, kname) : mrb->eStandardError_class;
  if (mrb_nil_p(mrb_obj_value(k)) && !(k->builtin && (strcmp(k->name, "Object") == 0 || mrbbc_const_defined(k->name)))) {
    k = mrb->eStandardError_class;
  }
  mrb_value obj = mrb_obj_value(mrb_data_object_alloc(mrb, k, NULL, NULL));
  mrb_iv_set(mrb, obj, mrb_intern_lit(mrb, "@mesg"), msg);
  return obj;
}
#ifdef NFCX_MRUBY_CXX_EXCEPTION
/* a C++ try: in C++ code every raise of the layer is a throw (a C++ exception of another kind goes on through) */
static inline mrb_value mrb_protect_error(mrb_state *mrb, mrb_protect_error_func *body, void *userdata, mrb_bool *error) {
  if (error) *error = 0;
  try {
    return body(mrb, userdata);
  } catch (const nfcx_cxx_raise &e) {
    if (error) *error = 1;
    return e.exc;
  }
}
#else
static inline mrb_value mrb_protect_error(mrb_state *mrb, mrb_protect_error_func *body, void *userdata, mrb_bool *error) {
  struct nfcx_protect_ctx ctx = {mrb, body, userdata, mrb_nil_value()};
  MrbbcCallError err;
  memset(&err, 0, sizeof err);
  if (mrbbc_protect(nfcx_protect_trampoline, &ctx, &err)) {
    if (error) *error = 0;
    return ctx.result;
  }
  if (error) *error = 1;
  return nfcx_error_object(mrb, &err);
}
#endif
static inline RException *mrb_exc_ptr(mrb_value e) {
  static RException exc_buf;
  static RBasic mesg_buf;
  mrb_value m = mrb_iv_get(nfcx_M, e, mrb_intern_lit(nfcx_M, "@mesg"));
  if (!mrb_string_p(m)) m = mrb_iv_get(nfcx_M, e, "mesg");  /* the runtime's own exception object's message */
  if (mrb_string_p(m)) {
    mesg_buf.v = m;
    mesg_buf.tt = MRB_TT_STRING;
    exc_buf.mesg = &mesg_buf;
  } else {
    exc_buf.mesg = NULL;
  }
  exc_buf.v = e;
  return &exc_buf;
}
#define MRB_EXC_EXIT_P(exc) (strcmp(mrb_class(NULL, mrb_obj_value(exc))->name, "SystemExit") == 0)
static inline void mrb_gc_register(mrb_state *M, mrb_value v) { (void)M; mrbbc_gc_register(&v); }
static inline void mrb_gc_unregister(mrb_state *M, mrb_value v) { (void)M; mrbbc_gc_unregister(&v); }
static inline void mrb_gv_set(mrb_state *M, mrb_sym sym, mrb_value v) { (void)M; mrbbc_setglobal(nfcx_sym_name(sym), &v); }
static inline RClass *mrb_class_get_under(mrb_state *M, RClass *outer, const char *name) {
  return mrb_class_get_under_id(M, outer, mrb_intern_cstr(M, name));
}
static inline RClass *mrb_module_get_under(mrb_state *M, RClass *outer, const char *name) {
  return mrb_class_get_under(M, outer, name);
}
static inline mrb_state *mrb_open_core(void) {
  mrb_state *M = (mrb_state *)calloc(1, sizeof *M);
  if (M) nfcx_state_init(M);
  return M;
}
static inline void mrb_class_shrink(mrb_state *M) { (void)M; }

#ifndef E_STANDARD_ERROR
#define E_STANDARD_ERROR nfcx_class_named("StandardError", 1)
#endif
#ifndef E_RUNTIME_ERROR
#define E_RUNTIME_ERROR nfcx_class_named("RuntimeError", 1)
#endif
#ifndef E_ARGUMENT_ERROR
#define E_ARGUMENT_ERROR nfcx_class_named("ArgumentError", 1)
#endif
#ifndef E_TYPE_ERROR
#define E_TYPE_ERROR nfcx_class_named("TypeError", 1)
#endif

#include "mruby_host.h"

#endif /* C++ declarations */

#endif /* __cplusplus */
#endif /* NFCX_MRUBY_COMPAT_H */
