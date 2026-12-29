/* Native methods of the mrbbc compatibility layer (included from mruby.h): what a native mrbgem calls to make its classes,
 * modules, constants and methods, to read its arguments and yield to its block, and to keep its C data in Ruby objects.
 *
 * A registered method is a method of the runtime (an MDef) whose id is at least MRBBC_NATIVE_ID_BASE. A call of it goes to
 * mrbbc_native_user_call, then to nfcx_native_hook: the hook makes the call's frame (self, arguments, block) for mrb_get_args,
 * mrb_yield and mrb_block_given_p, roots the arguments and the block while the C function runs, and stores its result.
 *
 * Not here: methods of core classes other than Object (some work via mrb_define_method), Proc objects made in C, and
 * dynamic sends of unlisted native names. Unsupported forms raise NotImplementedError loudly rather than silently. */
#ifndef NFCX_MRUBY_NATIVE_H
#define NFCX_MRUBY_NATIVE_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <type_traits>

/* a counting runtime (MRBBC_RC, MRBBC_RC_VERIFY): a value the layer stores in a counted slot (a frame's, a register) is counted
 * there, because leaving the frame or overwriting the register releases it */
#if ((defined(MRBBC_RC) && MRBBC_RC) || (defined(MRBBC_RC_VERIFY) && MRBBC_RC_VERIFY)) && \
    !(defined(MRBBC_RC_DEFERRED) && MRBBC_RC_DEFERRED)
#define nfcx_rc_count(v) mrbbc_rc_inc_word((v).w)
#else
#define nfcx_rc_count(v) ((void)0)
#endif

/* the frame of the native call in progress (the innermost one is the top of nfcx_frames) */
/* File-scope state is inline (one copy for the whole program, as C++17 variables): a gem's translation units register into and
 * read the same method registry, frames and data domain. */
typedef struct nfcx_frame {
  mrb_value self;
  mrb_int argc;            /* the arguments, not counting self */
  const mrb_value *argv;   /* argv[0] is the first argument (self is the runtime's argv[-1]) */
  mrb_value blk;           /* the block, or nil */
  struct RProc *proc;      /* the method's proc when it was defined from one (mrb_proc_cfunc_env_get), else NULL */
  char *cstr_one;          /* single malloc'd 'z' copy owned by this frame (NULL when none) */
  char **cstr_more;        /* overflow list when a call makes more than one 'z' copy */
  int cstr_n;              /* count of entries in cstr_more */
} nfcx_frame;

static inline void nfcx_frame_free_cstrs(nfcx_frame *f) {
  if (f->cstr_one != NULL) {
    free(f->cstr_one);
    f->cstr_one = NULL;
  }
  if (f->cstr_more != NULL) {
    for (int j = 0; j < f->cstr_n; j++) free(f->cstr_more[j]);
    free(f->cstr_more);
    f->cstr_more = NULL;
    f->cstr_n = 0;
  }
}

static inline void nfcx_frame_track_cstr(nfcx_frame *f, char *s) {
  if (f->cstr_one == NULL) {
    f->cstr_one = s;
    return;
  }
  char **p = (char **)realloc(f->cstr_more, sizeof(char *) * (size_t)(f->cstr_n + 1));
  if (p == NULL) {
    free(s);
    mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  f->cstr_more = p;
  f->cstr_more[f->cstr_n++] = s;
}

inline nfcx_frame *nfcx_frames = NULL;
inline int nfcx_frame_n = 0, nfcx_frame_cap = 0;
inline mrb_state *nfcx_M = NULL;

inline nfcx_frame *nfcx_top_frame(void) {
  if (nfcx_frame_n == 0) mrbbc_raise("RuntimeError", "a native method's argument is read outside a native method");
  return &nfcx_frames[nfcx_frame_n - 1];
}

/* the flags of an mrb_mt_entry row (MRB_MT_ENTRY): the aspec in the low 24 bits */
#define MRB_MT_PRIVATE (1u << 25)
#define MRB_MT_FUNC (1u << 24)
#define MRB_MT_ASPEC_MASK ((1u << 24) - 1)

/* the registry of native methods: an entry has the ids MRBBC_NATIVE_ID_BASE + first .. + first + n - 1, its own method
 * (n 1) or the rows of a static method table (rows, MRB_MT_INIT_ROM), in the order of first */
typedef struct nfcx_native {
  mrb_func_t fn;
  mrb_aspec aspec;
  uintptr_t owner;
  const char *name;
  struct RProc *proc;  /* the proc it was defined from (mrb_define_method_raw), else NULL */
  const struct mrb_mt_entry *rows;
  int first, n;
} nfcx_native;

inline nfcx_native *nfcx_natives = NULL;
inline int nfcx_native_n = 0, nfcx_native_cap = 0, nfcx_native_ids = 0;

static inline nfcx_native *nfcx_native_new(uintptr_t owner, int n) {
  nfcx_native *e;
  if (nfcx_native_n == nfcx_native_cap) {
    int cap = nfcx_native_cap + 16; /* by steps: a table is one entry, so few are made, and a small heap pays for each */
    nfcx_native *p = (nfcx_native *)realloc(nfcx_natives, sizeof *p * (size_t)cap);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    nfcx_natives = p;
    nfcx_native_cap = cap;
  }
  e = &nfcx_natives[nfcx_native_n++];
  memset(e, 0, sizeof *e);
  e->owner = owner;
  e->first = nfcx_native_ids;
  e->n = n;
  nfcx_native_ids += n;
  return e;
}

static inline int nfcx_native_add(uintptr_t owner, const char *name, mrb_func_t fn, mrb_aspec aspec) {
  nfcx_native *e = nfcx_native_new(owner, 1);
  e->fn = fn;
  e->aspec = aspec;
  e->name = name;
  return MRBBC_NATIVE_ID_BASE + e->first;
}

/* the entry of id offset k (0 <= k < nfcx_native_ids). The entry last found for a k is tried first: an entry never moves in
 * the registry nor changes its ids. */
inline unsigned short nfcx_native_hint[128];
static inline const nfcx_native *nfcx_native_at(int k) {
  unsigned short *hint = &nfcx_native_hint[k & 127];
  int lo = 0, hi = nfcx_native_n - 1;
  if (k - nfcx_natives[*hint].first >= 0 && k - nfcx_natives[*hint].first < nfcx_natives[*hint].n) return &nfcx_natives[*hint];
  while (lo < hi) {
    int mid = (lo + hi + 1) / 2;
    if (nfcx_natives[mid].first <= k) lo = mid;
    else hi = mid - 1;
  }
  if (lo <= 0xffff) *hint = (unsigned short)lo;
  return &nfcx_natives[lo];
}

#ifdef NFCX_MRUBY_CXX_EXCEPTION
/* the C function's call as C++ code: 0 when it returned (its value in *r), 1 when it raised (the error in *exc), 2 when another
 * C++ exception left it. The try is in a function of its own, which always returns: a C++ implementation whose exceptions
 * keep a stack of handler records (setjmp-based ones do) pushes one for a function with a try, and the hook that calls this
 * leaves by a raise (a longjmp), which would leave that record behind. */
static inline int nfcx_native_call_cxx(mrb_func_t fn, mrb_value self, mrb_value *r, mrb_value *exc) {
  try {
    *r = fn(nfcx_M, self);
    return 0;
  } catch (const nfcx_cxx_raise &e) {
    *exc = e.exc;
    return 1;
  } catch (...) {
    return 2;
  }
}
#endif

/* runs the C function fn as a native method call: its frame (self, the arguments, the block, proc), rooted while it runs.
 * argv[0] is self, argv[1..argc] the arguments, blk the block (nil when none). The direct entries (untyped shims) call it too. */
static inline int nfcx_native_invoke(mrb_func_t fn, struct RProc *proc, MV *ret, MV *argv, MV *blk, long argc) {
  nfcx_frame f;
  MV small[8], *buf = small;
  MrbbcGCFrame gc;
  mrb_value r;
  if (nfcx_frame_n == nfcx_frame_cap) {
    int cap = nfcx_frame_cap ? nfcx_frame_cap * 2 : 16;
    nfcx_frame *p = (nfcx_frame *)realloc(nfcx_frames, sizeof *p * (size_t)cap);
    if (p == NULL) (mrbbc_raise)("NoMemoryError", "failed to allocate memory");
    nfcx_frames = p;
    nfcx_frame_cap = cap;
  }
  /* the call's values live in a buffer the collector scans while the method runs: self, the arguments, then the block. The
   * buffer is filled after mrbbc_gc_enter, which clears the slots it roots. */
  if (argc + 2 > 8) {
    buf = (MV *)malloc(sizeof(MV) * (size_t)(argc + 2));
    if (buf == NULL) (mrbbc_raise)("NoMemoryError", "failed to allocate memory");
  }
  mrbbc_gc_enter(&gc, buf, argc + 2);
  for (long j = 0; j <= argc + 1; j++) {
    buf[j] = j <= argc ? argv[j] : *blk;
    nfcx_rc_count(buf[j]);
  }
  f.self = buf[0];
  f.argc = argc;
  f.argv = buf + 1;
  f.blk = buf[argc + 1];
  f.proc = proc;
  f.cstr_one = NULL;
  f.cstr_more = NULL;
  f.cstr_n = 0;
  nfcx_frames[nfcx_frame_n++] = f;
  const long arena = mrbbc_arena_save();
#ifdef NFCX_MRUBY_CXX_EXCEPTION
  /* the C function runs as C++ code; what it throws is raised here, after the C++ frames are gone (NFCX_MRUBY_CXX_EXCEPTION) */
  {
    int failed, saved = nfcx_runtime_zone;
    mrb_value exc = mrb_nil_value();
    nfcx_runtime_zone = 0;
    failed = nfcx_native_call_cxx(fn, f.self, &r, &exc);
    nfcx_runtime_zone = saved;
    nfcx_frame_free_cstrs(&nfcx_frames[nfcx_frame_n - 1]);
    nfcx_frame_n--;
    if (failed == 0) nfcx_rc_count(r);  /* (the caller's register, before the arena lets go of r) */
    mrbbc_arena_restore(arena);
    mrbbc_gc_leave(&gc);
    if (buf != small) free(buf);
    if (failed == 1) {
      mrb_value none = mrb_nil_value();
      mrbbc_raise_call(&exc, 1, &none);
    }
    if (failed == 2) (mrbbc_raise)("RuntimeError", "a C++ exception left a native method");
  }
#else
  r = fn(nfcx_M, f.self);
  nfcx_frame_free_cstrs(&nfcx_frames[nfcx_frame_n - 1]);
  nfcx_frame_n--;
  nfcx_rc_count(r);  /* (the caller's register, before the arena lets go of r) */
  mrbbc_arena_restore(arena);
  mrbbc_gc_leave(&gc);
  if (buf != small) free(buf);
#endif
  *ret = r;
  return 1;
}

/* the runtime's hook: runs the native method id (0 when id is not one of ours). argv[0] is self, argv[1..argc] the arguments. */
static inline int nfcx_native_hook(int id, MV *ret, MV *argv, MV *blk, long argc) {
  int k = id - MRBBC_NATIVE_ID_BASE;
  const nfcx_native *e;
  mrb_func_t fn;
  if (k < 0 || k >= nfcx_native_ids) return 0;
  e = nfcx_native_at(k);
  fn = e->rows != NULL ? e->rows[k - e->first].fn : e->fn;
  return nfcx_native_invoke(fn, e->proc, ret, argv, blk, argc);
}

/* a native called from the lowered code itself (--module-natives' entry points), with no call frame (body reads no
 * mrb_get_args): body's value in *ret, its raise left pending as the hook leaves one, and the arena it used let go */
template <class F>
static inline void nfcx_direct_native(MV *ret, F body) {
  const long arena = mrbbc_arena_save();
  mrb_value r = mrb_nil_value();
#ifdef NFCX_MRUBY_CXX_EXCEPTION
  int failed = 0, saved = nfcx_runtime_zone;
  mrb_value exc = mrb_nil_value();
  nfcx_runtime_zone = 0;
  try {
    r = body();
  } catch (const nfcx_cxx_raise &e) {
    exc = e.exc;
    failed = 1;
  } catch (...) {
    failed = 2;
  }
  nfcx_runtime_zone = saved;
  if (failed == 0) nfcx_rc_count(r);
  mrbbc_arena_restore(arena);
  if (failed == 1) {
    mrb_value none = mrb_nil_value();
    mrbbc_raise_call(&exc, 1, &none);
  }
  if (failed == 2) (mrbbc_raise)("RuntimeError", "a C++ exception left a native method");
#else
  r = body();
  nfcx_rc_count(r);
  mrbbc_arena_restore(arena);
#endif
  *ret = r;
}

static inline int nfcx_dup_alloc(MV *made, const MV *recv);  /* below, with the data objects */
/* installed by nfcx_state_init: the hooks of the mrbbc runtime, and the state the C functions get */
static inline void nfcx_native_install(mrb_state *M) {
  nfcx_M = M;
  mrbbc_set_native_hook(nfcx_native_hook);
  mrbbc_set_dup_alloc_hook(nfcx_dup_alloc);
}

/* the arity of an aspec, as the runtime's registration takes it (min, max; max -1 with a rest parameter) */
static inline void nfcx_arity(mrb_aspec aspec, long *min, long *max) {
  long req = (aspec >> 18) & 0x1f, opt = (aspec >> 13) & 0x1f, post = (aspec >> 7) & 0x1f;
  int rest = (int)((aspec >> 12) & 1);
  if (aspec & 0x7e) mrbbc_raise("NotImplementedError", "keyword arguments of a native method are not supported yet");
  *min = req + post;
  *max = rest ? -1 : req + opt + post;
}

/* a class or module as a runtime value (a superclass, an outer scope, a constant's owner). A core class is looked up by its
 * name when the runtime has it as a constant (StandardError, Object); String and Array are not subclassed here (the runtime
 * refuses that). */
inline mrb_value nfcx_class_value(RClass *c) {
  mrb_value v = mrb_obj_value(c);
  if (mrbbc_tag(&v) == MRBBC_CLS) return v;
  if (c->builtin && strcmp(c->name, "Object") == 0) {
    mrbbc_object_class(&v);
    return v;
  }
  if (c->builtin && mrbbc_const_defined(c->name)) {
    mrbbc_getconst(&v, c->name);
    return v;
  }
  static char msg[96];
  snprintf(msg, sizeof msg, "the core class %s is not available as a value in the mrbbc runtime", c->name);
  mrbbc_raise("NotImplementedError", msg);
  return v;
}

/* the class a method is defined on: a program, gem, or core class. */
static inline mrb_value nfcx_method_target(RClass *c) {
  return nfcx_class_value(c);
}

static inline void nfcx_define(mrb_value *target, int singleton, const char *name, mrb_func_t fn, mrb_aspec aspec) {
  long min = 0, max = 0;
  int id;
  nfcx_arity(aspec, &min, &max);
  id = nfcx_native_add(singleton ? (uintptr_t)0 : mrbbc_obj_identity(target), name, fn, aspec);
  if (singleton) mrbbc_def_singleton(target, name, id, min, max, 0);
  else mrbbc_def_in(target, name, id, min, max, 0);
}

/* ---- classes and modules, methods, constants ---- */

static inline RClass *nfcx_define_type(RClass *outer, const char *name, RClass *super, int is_module) {
  mrb_value cbase = mrb_nil_value(), sup = mrb_nil_value(), dst = mrb_nil_value(), target = mrb_nil_value();
  if (outer != NULL) cbase = nfcx_class_value(outer);
  if (is_module) {
    mrbbc_module(&dst, &cbase, name, &target);
  } else {
    if (super == NULL) super = nfcx_M->object_class;
    sup = nfcx_class_value(super);
    mrbbc_native_class(&dst, &cbase, &sup, name, &target);
  }
  return nfcx_class_of_value(dst);
}

static inline RClass *mrb_define_class(mrb_state *M, const char *name, RClass *super) { (void)M; return nfcx_define_type(NULL, name, super, 0); }
static inline RClass *mrb_define_class_under(mrb_state *M, RClass *outer, const char *name, RClass *super) {
  (void)M;
  return nfcx_define_type(outer, name, super, 0);
}
static inline RClass *mrb_define_module(mrb_state *M, const char *name) { (void)M; return nfcx_define_type(NULL, name, NULL, 1); }
static inline RClass *mrb_define_module_under(mrb_state *M, RClass *outer, const char *name) {
  (void)M;
  return nfcx_define_type(outer, name, NULL, 1);
}

static inline void mrb_define_method(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) {
  mrb_value t;
  (void)M;
  t = nfcx_method_target(c);
  nfcx_define(&t, 0, name, fn, aspec);
}
static inline void mrb_define_class_method(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) {
  mrb_value t;
  (void)M;
  t = nfcx_method_target(c);
  nfcx_define(&t, 1, name, fn, aspec);
}
/* a module function is a singleton method here; mruby's private instance copy is not made */
static inline void mrb_define_module_function(mrb_state *M, RClass *c, const char *name, mrb_func_t fn, mrb_aspec aspec) {
  mrb_define_class_method(M, c, name, fn, aspec);
}
static inline void mrb_define_alias(mrb_state *M, RClass *c, const char *alias_name, const char *orig_name) {
  mrb_value t = nfcx_method_target(c);
  uintptr_t owner = mrbbc_obj_identity(&t);
  for (int i = nfcx_native_n - 1; i >= 0; i--) {
    const nfcx_native *e = &nfcx_natives[i];
    if (e->owner != owner) continue;
    if (e->rows != NULL) {
      for (int j = e->n - 1; j >= 0; j--) {
        if (strcmp(nfcx_sym_name(e->rows[j].key), orig_name) == 0) {
          mrb_define_method(M, c, alias_name, e->rows[j].fn, e->rows[j].flags & MRB_MT_ASPEC_MASK);
          return;
        }
      }
    } else if (e->name != NULL && strcmp(e->name, orig_name) == 0) {
      mrb_define_method(M, c, alias_name, e->fn, e->aspec);
      return;
    }
  }
  mrbbc_raise("NotImplementedError", "mrb_define_alias of a non-native method is not lowered yet");
}

/* ---- method tables: rows of a static table, as the fork's ROM method tables (MRB_MT_ENTRY) are ----
 * A row names its method in Ruby spelling ("fill_rect", "width=", "empty?"), where the fork's row names a presym id; the
 * fork's presym list is its build's, so a gem's rows are written with the names. nfcx_mt_define registers each row. */
typedef struct nfcx_mt_row {
  mrb_func_t fn;
  const char *name;
  mrb_aspec aspec;
} nfcx_mt_row;
#define NFCX_MT_ENTRY(fn, name, aspec) { (fn), (name), (aspec) },

static inline void nfcx_mt_define(mrb_state *M, RClass *c, const nfcx_mt_row *rows, size_t n, int singleton) {
  mrb_value t = nfcx_method_target(c);
  size_t i;
  (void)M;
  for (i = 0; i < n; i++) nfcx_define(&t, singleton, rows[i].name, rows[i].fn, rows[i].aspec);
}

/* ---- the argument parser: mrb_get_args ----
 * Specifiers: o (value), S (String), A (Array), H (Hash), i (Integer), b (truthiness), n (Symbol), z and s (C string; s also
 * takes the length), & (block, nil if none), * (the rest of the arguments, as a pointer and a count, last). '|' starts the
 * optional arguments; '!' and '?' are accepted and ignored. A missing optional argument leaves its variable as it was.
 * Keywords (':') and floats are not supported yet. */
static inline double mrb_as_float(mrb_state *M, mrb_value v);  /* below, with the API batch */
static inline int nfcx_spec_takes(char c) { return c == 's' || c == 'd' ? 2 : 1; }
static inline int nfcx_spec_known(char c) {
  switch (c) {
    case 'o': case 'S': case 'A': case 'H': case 'i': case 'b': case 'n': case 'z': case 's': case 'f': case 'd': return 1;
    default: return 0;
  }
}

static inline char *nfcx_cstr_copy(mrb_value s) {
  mrb_int n = RSTRING_LEN(s);
  char *out = (char *)malloc((size_t)n + 1);
  if (out == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  memcpy(out, RSTRING_PTR(s), (size_t)n);
  out[n] = 0;
  return out;
}

inline void nfcx_type_error(mrb_value v, const char *want) {
  char msg[160];
  snprintf(msg, sizeof msg, "no implicit conversion of %s into %s", mrb_class(nfcx_M, v)->name, want);
  mrbbc_raise("TypeError", msg);
}

#ifndef MRB_KWARGS_DEFINED
#define MRB_KWARGS_DEFINED
typedef struct mrb_kwargs {
  uint32_t num;
  uint32_t required;
  const mrb_sym *table;
  mrb_value *values;
  mrb_value *rest;
} mrb_kwargs;
#endif

static inline void *mrb_data_get_ptr(mrb_state *M, mrb_value v, const mrb_data_type *t);  /* below */
inline mrb_int mrb_as_int(mrb_state *M, mrb_value v);                                       /* below */
__attribute__((noinline, noclone)) inline mrb_int nfcx_get_args_v(mrb_state *M, const char *fmt, va_list ap) {
  nfcx_frame *f = nfcx_top_frame();
  const char *p;
  mrb_int req = 0, opt = 0, post = 0, i = 0, argc = f->argc;
  int seen_opt = 0, rest = 0, has_kw = 0, has_kw_hash = 0, in_rest = 0;
  mrb_value kw_hash = mrb_nil_value();
  (void)M;
  for (p = fmt; *p; p++) {
    if (*p == '|') seen_opt = 1;
    else if (*p == '*') rest = 1;
    else if (*p == ':') has_kw = 1;
    else if (*p == '&' || *p == '!' || *p == '?') continue;
    else if (nfcx_spec_known(*p)) {
      if (rest) post++;
      else if (seen_opt) opt++;
      else req++;
    } else {
      char msg[96];
      snprintf(msg, sizeof msg, "mrb_get_args: specifier '%c' is not supported yet", *p);
      mrbbc_raise("NotImplementedError", msg);
    }
  }
  if (has_kw && argc > 0 && mrb_type(f->argv[argc - 1]) == MRB_TT_HASH) {
    kw_hash = f->argv[--argc];
    has_kw_hash = 1;
  }
  if (argc < req + post || (!rest && argc > req + opt + post)) {
    char msg[160], expected[48];
    if (rest) snprintf(expected, sizeof expected, "%ld+", (long)(req + post));
    else if (opt > 0) snprintf(expected, sizeof expected, "%ld..%ld", (long)(req + post), (long)(req + opt + post));
    else snprintf(expected, sizeof expected, "%ld", (long)(req + post));
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %s)", (long)argc, expected);
    mrbbc_raise("ArgumentError", msg);
  }
  for (p = fmt; *p; p++) {
    char c = *p;
    if (c == '|' || c == '!' || c == '?') continue;
    if (c == '&') {
      mrb_value *out = va_arg(ap, mrb_value *);
      *out = f->blk;
      continue;
    }
    if (c == ':') {
      const mrb_kwargs *kw = va_arg(ap, const mrb_kwargs *);
      long hlen = has_kw_hash ? mrbbc_hash_size(&kw_hash) : 0;
      if (kw->rest != NULL) *kw->rest = mrb_hash_new(M);
      for (uint32_t j = 0; j < kw->num; j++) {
        mrb_value sym_k = mrb_symbol_value(kw->table[j]);
        int found = 0;
        for (long hi = 0; hi < hlen; hi++) {
          mrb_value k;
          mrbbc_hash_key(&k, &kw_hash, hi);
          nfcx_out(k);
          if (nfcx_eq(k, sym_k)) {
            mrb_value v;
            mrbbc_hash_val(&v, &kw_hash, hi);
            kw->values[j] = nfcx_out(v);
            found = 1;
            break;
          }
        }
        if (!found) {
          if (j < kw->required) {
            char msg[160];
            snprintf(msg, sizeof msg, "missing keyword: :%s", nfcx_sym_name(kw->table[j]));
            mrbbc_raise("ArgumentError", msg);
          }
          kw->values[j] = mrb_nil_value();
        }
      }
      for (long hi = 0; hi < hlen; hi++) {
        mrb_value k;
        int matched = 0;
        mrbbc_hash_key(&k, &kw_hash, hi);
        nfcx_out(k);
        for (uint32_t j = 0; j < kw->num; j++) {
          if (nfcx_eq(k, mrb_symbol_value(kw->table[j]))) { matched = 1; break; }
        }
        if (!matched) {
          if (kw->rest != NULL) {
            mrb_value v;
            mrbbc_hash_val(&v, &kw_hash, hi);
            mrb_hash_set(M, *kw->rest, k, nfcx_out(v));
          } else {
            char msg[160];
            const char *kn = mrb_type(k) == MRB_TT_SYMBOL ? nfcx_sym_name(mrb_symbol(k)) : "?";
            snprintf(msg, sizeof msg, "unknown keyword: :%s", kn);
            mrbbc_raise("ArgumentError", msg);
          }
        }
      }
      continue;
    }
    if (c == '*') {
      mrb_value **out = va_arg(ap, mrb_value **);
      mrb_int *n = va_arg(ap, mrb_int *);
      mrb_int avail = argc - post;
      mrb_int m = avail > i ? avail - i : 0;
      *out = (mrb_value *)(f->argv + i);
      *n = m;
      i += m;
      in_rest = 1;
      continue;
    }
    if (!in_rest && i >= argc - post) {  /* a missing optional argument: skip its pointers, keep the caller's values */
      for (int k = 0; k < nfcx_spec_takes(c); k++) (void)va_arg(ap, void *);
      continue;
    }
    {
      mrb_value v = f->argv[i++];
      switch (c) {
        case 'o': *va_arg(ap, mrb_value *) = v; break;
        case 'S':
          if (mrb_type(v) != MRB_TT_STRING) nfcx_type_error(v, "String");
          *va_arg(ap, mrb_value *) = v;
          break;
        case 'A':
          if (mrb_type(v) != MRB_TT_ARRAY) nfcx_type_error(v, "Array");
          *va_arg(ap, mrb_value *) = v;
          break;
        case 'H':
          if (mrb_type(v) != MRB_TT_HASH) nfcx_type_error(v, "Hash");
          *va_arg(ap, mrb_value *) = v;
          break;
        case 'i': *va_arg(ap, mrb_int *) = mrb_as_int(M, v); break;
        case 'b': *va_arg(ap, mrb_bool *) = mrb_test(v); break;
        case 'd': {
          /* the data pointer of an object of the type (TypeError for another), or NULL for nil with '!' after it */
          void **out = va_arg(ap, void **);
          const mrb_data_type *t = va_arg(ap, const mrb_data_type *);
          *out = p[1] == '!' && mrb_nil_p(v) ? NULL : mrb_data_get_ptr(M, v, t);
          break;
        }
        case 'f': *va_arg(ap, double *) = mrb_as_float(M, v); break;
        case 'n':
          if (mrb_type(v) != MRB_TT_SYMBOL) nfcx_type_error(v, "Symbol");
          *va_arg(ap, mrb_sym *) = mrb_symbol(v);
          break;
        case 'z':
        case 's': {
          const char **out;
          mrb_int *len = NULL;
          if (mrb_type(v) != MRB_TT_STRING) nfcx_type_error(v, "String");
          out = va_arg(ap, const char **);
          if (c == 's') len = va_arg(ap, mrb_int *);
          /* The native frame roots v. Only z requires a NUL terminator: in place when the buffer has room, else a copy
           * owned by the frame and freed when the native call returns or raises. */
          if (c == 's') {
            *out = RSTRING_PTR(v);
          } else {
            const char *z = mrbbc_str_cstr_inplace(&v);
            if (z != NULL) {
              *out = z;
            } else {
              char *copy = nfcx_cstr_copy(v);
              nfcx_frame_track_cstr(f, copy);
              *out = copy;
            }
          }
          if (len != NULL) *len = RSTRING_LEN(v);
          break;
        }
        default: break;
      }
    }
  }
  return argc;
}

#ifndef NFCX_ARGS_INLINE
#if !defined(__EMSCRIPTEN__) && (defined(__unix__) || defined(__APPLE__) || defined(_WIN32)) /* (not where code size matters) */
#define NFCX_ARGS_INLINE 1
#else
#define NFCX_ARGS_INLINE 0
#endif
#endif
#if NFCX_ARGS_INLINE
/* The usual calls of mrb_get_args, resolved where they are written (the format is a literal): o, S, A, H, i, b, f and n with
 * the arguments they ask for, s with its two, & for the block, and after | the ones the call may leave out (their variables
 * keep the caller's values). left: the arguments not taken yet. 0 for any other format or argument: nfcx_get_args_v then does
 * it all, errors included. */
static inline __attribute__((always_inline)) int nfcx_args_direct(const nfcx_frame *f, const MV *argv, mrb_int left, bool opt,
                                                                  const char *fmt) {
  (void)f, (void)argv, (void)opt;
  if (*fmt == '|') fmt++;
  return *fmt == 0 && left == 0;
}
template <class T, class... R>
static inline __attribute__((always_inline)) int nfcx_args_direct(const nfcx_frame *f, const MV *argv, mrb_int left, bool opt,
                                                                  const char *fmt, T *out, R... rest);
/* (s: the bytes, as chars or as unsigned ones, and their count) */
template <class... R>
static inline __attribute__((always_inline)) int nfcx_args_direct(const nfcx_frame *f, const MV *argv, mrb_int left, bool opt,
                                                                  const char *fmt, const char **out, mrb_int *len, R... rest) {
  if (*fmt != 's' || left == 0 || mrbbc_tag(argv) != MRBBC_STR) return 0;
  {
    const char *bytes = NULL;
    long count = 0;
    mrbbc_str_view(argv, &bytes, &count);
    *out = bytes;
    *len = (mrb_int)count;
  }
  return nfcx_args_direct(f, argv + 1, left - 1, opt, fmt + 1, rest...);
}
template <class... R>
static inline __attribute__((always_inline)) int nfcx_args_direct(const nfcx_frame *f, const MV *argv, mrb_int left, bool opt,
                                                                  const char *fmt, const unsigned char **out, mrb_int *len,
                                                                  R... rest) {
  if (*fmt != 's' || left == 0 || mrbbc_tag(argv) != MRBBC_STR) return 0;
  {
    const char *bytes = NULL;
    long count = 0;
    mrbbc_str_view(argv, &bytes, &count);
    *out = (const unsigned char *)bytes;
    *len = (mrb_int)count;
  }
  return nfcx_args_direct(f, argv + 1, left - 1, opt, fmt + 1, rest...);
}
template <class T, class... R>
static inline __attribute__((always_inline)) int nfcx_args_direct(const nfcx_frame *f, const MV *argv, mrb_int left, bool opt,
                                                                  const char *fmt, T *out, R... rest) {
  if (*fmt == '|') {
    opt = true;
    fmt++;
  }
  if constexpr (std::is_same<T, mrb_value>::value) {
    if (*fmt == '&') {
      *out = f->blk;
      return nfcx_args_direct(f, argv, left, opt, fmt + 1, rest...);
    }
  }
  if (left == 0) {
    /* nothing left: the rest of the format is what the call may leave out, each letter of a kind that takes one variable */
    if (!opt) return 0;
    if (*fmt != 'o' && *fmt != 'S' && *fmt != 'A' && *fmt != 'H' && *fmt != 'i' && *fmt != 'b' && *fmt != 'f' && *fmt != 'n') return 0;
    return nfcx_args_direct(f, argv, 0, true, fmt + 1, rest...);
  }
  if constexpr (std::is_same<T, mrb_value>::value) {
    if (*fmt == 'S') {
      if (mrbbc_tag(argv) != MRBBC_STR) return 0;
    } else if (*fmt == 'A') {
      if (mrbbc_tag(argv) != MRBBC_ARY) return 0;
    } else if (*fmt == 'H') {
      if (mrbbc_tag(argv) != MRBBC_HASH) return 0;
    } else if (*fmt != 'o') {
      return 0;
    }
    *out = *argv;
  } else if constexpr (std::is_same<T, mrb_int>::value || std::is_same<T, mrb_sym>::value) {
    /* (mrb_int and mrb_sym may be one type: the letter says which is asked for) */
    if (*fmt == 'i' && std::is_same<T, mrb_int>::value) {
      if (mrbbc_tag(argv) != MRBBC_INT) return 0;
      *out = (T)mrb_fixnum(*argv);
    } else if (*fmt == 'n' && std::is_same<T, mrb_sym>::value) {
      if (mrbbc_tag(argv) != MRBBC_SYM) return 0;
      *out = (T)mrb_symbol(*argv);
    } else {
      return 0;
    }
  } else if constexpr (std::is_same<T, mrb_bool>::value) {
    if (*fmt != 'b') return 0;
    *out = mrb_test(*argv);
  } else if constexpr (std::is_same<T, double>::value) {
    if (*fmt != 'f' || mrbbc_tag(argv) != MRBBC_INT) return 0;
    *out = (double)mrb_fixnum(*argv);
  } else {
    return 0;
  }
  return nfcx_args_direct(f, argv + 1, left - 1, opt, fmt + 1, rest...);
}
#endif
static inline mrb_int nfcx_get_args_slow(mrb_state *M, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  mrb_int argc = nfcx_get_args_v(M, fmt, ap);
  va_end(ap);
  return argc;
}
template <class... T>
static inline __attribute__((always_inline)) mrb_int mrb_get_args(mrb_state *M, const char *fmt, T... out) {
#if NFCX_ARGS_INLINE
  const nfcx_frame *f = nfcx_top_frame();
  if (f->argc <= (mrb_int)sizeof...(T) && nfcx_args_direct(f, f->argv, f->argc, false, fmt, out...)) return f->argc;
#endif
  return nfcx_get_args_slow(M, fmt, out...);
}

static inline mrb_value mrb_get_arg1(mrb_state *M) {
  mrb_value v = mrb_nil_value();
  mrb_get_args(M, "o", &v);
  return v;
}

/* ---- blocks and yield ---- */

static inline mrb_bool mrb_block_given_p(mrb_state *M) {
  (void)M;
  return !mrb_nil_p(nfcx_top_frame()->blk);
}

static inline mrb_value nfcx_yield_raw(mrb_value blk, mrb_int argc, const mrb_value *argv) {
  MV *vec, small[16];
  mrb_value ret;
  mrb_int k;
  vec = argc < 16 ? small : (MV *)malloc(sizeof(MV) * (size_t)(argc + 1));
  if (vec == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  vec[0] = mrb_nil_value();
  for (k = 0; k < argc; k++) vec[k + 1] = argv[k];
  mrbbc_yield(&ret, &blk, vec, (long)argc);
  if (vec != small) free(vec);
  return nfcx_out(ret);
}
#ifdef NFCX_MRUBY_CXX_EXCEPTION
struct nfcx_yield_job {
  mrb_value blk;
  mrb_int argc;
  const mrb_value *argv;
  mrb_value ret;
};
static inline void nfcx_yield_body(void *p) {
  struct nfcx_yield_job *j = (struct nfcx_yield_job *)p;
  j->ret = nfcx_yield_raw(j->blk, j->argc, j->argv);
}
/* the yield, protected as mrb_funcall is: a raise in the block comes out as a C++ throw (in C++ code) */
static inline mrb_value mrb_yield_argv(mrb_state *M, mrb_value blk, mrb_int argc, const mrb_value *argv) {
  struct nfcx_yield_job j = {blk, argc, argv, mrb_nil_value()};
  MrbbcCallError err;
  int saved = nfcx_runtime_zone, ok;
  if (mrb_nil_p(blk)) mrbbc_raise("LocalJumpError", "no block given (yield)");
  memset(&err, 0, sizeof err);
  nfcx_runtime_zone = 1;
  ok = mrbbc_protect(nfcx_yield_body, &j, &err);
  nfcx_runtime_zone = saved;
  if (!ok) nfcx_raise_error(M, &err);
  return j.ret;
}
#else
static inline mrb_value mrb_yield_argv(mrb_state *M, mrb_value blk, mrb_int argc, const mrb_value *argv) {
  (void)M;
  if (mrb_nil_p(blk)) mrbbc_raise("LocalJumpError", "no block given (yield)");
  return nfcx_yield_raw(blk, argc, argv);
}
#endif
static inline mrb_value mrb_yield(mrb_state *M, mrb_value blk, mrb_value arg) { return mrb_yield_argv(M, blk, 1, &arg); }

/* ---- objects, instances and C data ---- */

static inline mrb_value mrb_obj_new(mrb_state *M, RClass *c, mrb_int argc, const mrb_value *argv) {
  RObject *o = mrb_obj_alloc(M, MRB_TT_OBJECT, c);
  mrb_value v = o->v;
  mrb_funcall_argv(M, v, mrb_intern_cstr(M, "initialize"), argc, argv);
  return v;
}
static inline int mrb_obj_is_instance_of(mrb_state *M, mrb_value v, RClass *c) {
  return strcmp(mrb_class(M, v)->name, c->name) == 0;
}

/* C data: an object of its class with a hidden instance variable that holds a foreign value of this layer, which holds the
 * pointer. DATA_PTR reads the pointer. The fork's data-type descriptors are kept: a type's ivars name instance variables that
 * are slots of its struct (read and written there, by kind), and its VALUE slots are marked by the collector while the object
 * lives, so a slot must hold nil or a live value at all times (the allocation sets none; the caller initializes its struct). */
inline mrb_int mrb_as_int(mrb_state *M, mrb_value v);  /* below, with the API batch */
/* The box's pointer is the C data's: slot is where it lives. For an object of mrb_data_object_alloc that is the object's own
 * data field, so DATA_PTR and a direct write of the field (RData::data) are one storage. */
typedef struct nfcx_data_box {
  void *own;
  void **slot;
  const mrb_data_type *t;
} nfcx_data_box;

inline const char nfcx_data_domain_tag = 0;
static const char nfcx_data_ivar[] = "__nfcx_data";

static inline void nfcx_data_release(void *box_v) {
  nfcx_data_box *b = (nfcx_data_box *)box_v;
  if (b->t != NULL && b->t->dfree != NULL && (*b->slot) != NULL) b->t->dfree(nfcx_M, (*b->slot));
  free(b);
}

/* the collector's mark of a data box: its VALUE slots */
inline void nfcx_data_mark(void *box_v) {
  const nfcx_data_box *b = (const nfcx_data_box *)box_v;
  size_t i;
  if (b->t == NULL || b->t->ivars == NULL || *b->slot == NULL) return;
  for (i = 0; i < b->t->ivar_count; i++)
    if (b->t->ivars[i].kind == MRB_DATA_IVAR_VALUE)
      mrbbc_gc_mark((const MV *)((const char *)(*b->slot) + b->t->ivars[i].offset));
}

/* The runtime's inline caches of the ivars natives name by symbol, a cell per symbol (a symbol that takes another's cell
 * empties it first): the variable's slot is known without a lookup of its name. */
#ifndef NFCX_IV_CELLS
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32) /* (as mrbrt's MRBBC_SMALL_SYMBOLS) */
#define NFCX_IV_CELLS 64
#else
#define NFCX_IV_CELLS 8 /* (little RAM) */
#endif
#endif
struct nfcx_iv_cell {
  union { char b[MRBBC_IVAR_IC_BYTES]; long long l; double d; void *p; } ic;
  mrb_sym sym;
  const char *name; /* the runtime's own string of the name, which it knows by its address */
};
inline nfcx_iv_cell nfcx_iv_cells[NFCX_IV_CELLS];
static inline nfcx_iv_cell *nfcx_iv_cell_of(mrb_sym sym) {
  nfcx_iv_cell *c = &nfcx_iv_cells[(size_t)sym % NFCX_IV_CELLS];
  if (c->sym != sym) {
    mrb_value name = mrb_symbol_value(sym);
    memset(&c->ic, 0, sizeof c->ic);
    c->sym = sym;
    c->name = mrbbc_sym_name(mrbbc_sym_index(&name));
  }
  return c;
}

#define NFCX_DATA_CELLS (NFCX_IV_CELLS / 4) /* (a power of two) */
inline char nfcx_data_cells[NFCX_DATA_CELLS][MRBBC_IVAR_IC_BYTES] __attribute__((aligned(8)));
static inline nfcx_data_box *nfcx_data_box_of(mrb_value v) {
  return (nfcx_data_box *)mrbbc_ivar_foreign(&v, nfcx_data_ivar, &nfcx_data_domain_tag, nfcx_data_cells, NFCX_DATA_CELLS);
}

static inline void mrb_data_init(mrb_value v, void *p, const mrb_data_type *t) {
  nfcx_data_box *b = nfcx_data_box_of(v);
  if (b != NULL) {
    *b->slot = p;
    b->t = t;
    return;
  }
  b = (nfcx_data_box *)malloc(sizeof *b);
  mrb_value box;
  if (b == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  b->own = p;
  b->slot = &b->own;
  b->t = t;
  mrbbc_foreign_new_marked(&box, &nfcx_data_domain_tag, b, nfcx_data_release, nfcx_data_mark);
  mrbbc_arena_keep(&box);  /* (held across the ivar's allocation) */
  mrbbc_setiv(&v, nfcx_data_ivar, &box);
}

/* dup and clone of a C data object (mrbrt.c's dup alloc hook): the copy is a new instance with a data box of its own, empty,
 * of the same type, as mruby's copy of an MRB_TT_DATA object has no data until its initialize_copy makes it. Sharing the
 * original's box would make the copy an alias of the original's C struct. */
static inline int nfcx_dup_alloc(MV *made, const MV *recv) {
  nfcx_data_box *b;
  MV cls;
  if (mrbbc_tag(recv) != MRBBC_OBJ) return 0;
  b = nfcx_data_box_of(*recv);
  if (b == NULL) return 0;
  mrbbc_obj_class(&cls, recv);
  mrbbc_alloc(made, &cls);
  mrb_data_init(*made, NULL, b->t);
  return 1;
}

static inline RData *mrb_data_object_alloc(mrb_state *M, RClass *c, void *p, const mrb_data_type *t) {
  RObject *o = mrb_obj_alloc(M, MRB_TT_DATA, c);
  nfcx_data_box *b;
  mrb_data_init(o->v, p, t);
  b = nfcx_data_box_of(o->v);
  b->slot = &o->data;  /* the object's own field is the pointer from now on */
  o->data = p;
  o->type = t;
  return o;
}

static inline void *mrb_data_check_get_ptr(mrb_state *M, mrb_value v, const mrb_data_type *t) {
  nfcx_data_box *b;
  (void)M;
  b = nfcx_data_box_of(v);
  if (b == NULL || (t != NULL && b->t != t)) return NULL;
  return (*b->slot);
}
static inline void *mrb_data_get_ptr(mrb_state *M, mrb_value v, const mrb_data_type *t) {
  void *p = mrb_data_check_get_ptr(M, v, t);
  if (p == NULL) mrbbc_raise("TypeError", "wrong argument type (not this C data)");
  return p;
}
static inline void *nfcx_data_ptr(mrb_value v) { return mrb_data_check_get_ptr(nfcx_M, v, NULL); }
static inline void *nfcx_data_ptr(RObject *o) { return nfcx_data_ptr(o->v); }
/* DATA_PTR(d) = p works: it is a reference to the pointer the object holds */
static inline void *&nfcx_data_ptr_ref(mrb_value v) {
  nfcx_data_box *b = nfcx_data_box_of(v);
  // A data class's initialize may read or assign DATA_PTR before installing its type with mrb_data_init.
  if (b == NULL) {
    mrb_data_init(v, NULL, NULL);
    b = nfcx_data_box_of(v);
  }
  return (*b->slot);
}
static inline void *&nfcx_data_ptr_ref(RObject *o) { return nfcx_data_ptr_ref(o->v); }
#define DATA_PTR(d) nfcx_data_ptr_ref(d)
static inline const mrb_data_type *nfcx_data_type_of(mrb_value v) {
  nfcx_data_box *b = nfcx_data_box_of(v);
  return b != NULL ? b->t : NULL;
}
static inline const mrb_data_type *nfcx_data_type_of(RObject *o) { return nfcx_data_type_of(o->v); }
#define DATA_TYPE(d) nfcx_data_type_of(d)

/* the descriptor of a data type's ivar by name, or NULL */
static inline const struct mrb_data_ivar *nfcx_data_slot(const mrb_data_type *t, const char *name) {
  size_t i;
  if (t == NULL || t->ivars == NULL) return NULL;
  for (i = 0; i < t->ivar_count; i++)
    if (strcmp(nfcx_sym_name(t->ivars[i].sym), name) == 0) return &t->ivars[i];
  return NULL;
}

/* the value of the described ivar s of the data object whose box is b */
static inline mrb_value nfcx_data_iv_get(mrb_state *M, nfcx_data_box *b, const struct mrb_data_ivar *s) {
  (void)M;
  {
    const char *p = (const char *)(*b->slot) + s->offset;
    switch (s->kind) {
      case MRB_DATA_IVAR_VALUE: return *(const mrb_value *)p;
      case MRB_DATA_IVAR_INT: return mrb_fixnum_value(*(const mrb_int *)p);
      case MRB_DATA_IVAR_SYMBOL: return mrb_symbol_value(*(const mrb_sym *)p);
      case MRB_DATA_IVAR_BOOL: return *(const mrb_bool *)p ? mrb_true_value() : mrb_false_value();
      case MRB_DATA_IVAR_INT_OR_NIL: {
        const struct mrb_data_int_or_nil *n = (const struct mrb_data_int_or_nil *)p;
        return n->present ? mrb_fixnum_value(n->value) : mrb_nil_value();
      }
      default: mrbbc_raise("NotImplementedError", "a data ivar of this kind is not supported");
    }
  }
  return mrb_nil_value();
}

static inline void nfcx_data_iv_set(mrb_state *M, nfcx_data_box *b, const struct mrb_data_ivar *s, mrb_value v) {
  (void)M;
  {
    char *p = (char *)(*b->slot) + s->offset;
    switch (s->kind) {
      case MRB_DATA_IVAR_VALUE: *(mrb_value *)p = v; break;
      case MRB_DATA_IVAR_INT: *(mrb_int *)p = mrb_as_int(M, v); break;
      case MRB_DATA_IVAR_SYMBOL: *(mrb_sym *)p = mrb_symbol(v); break;
      case MRB_DATA_IVAR_BOOL: *(mrb_bool *)p = mrb_test(v); break;
      case MRB_DATA_IVAR_INT_OR_NIL: {
        struct mrb_data_int_or_nil *n = (struct mrb_data_int_or_nil *)p;
        n->present = !mrb_nil_p(v);
        n->value = n->present ? mrb_as_int(M, v) : 0;
        break;
      }
      default: mrbbc_raise("NotImplementedError", "a data ivar of this kind is not supported");
    }
  }
}

static inline mrb_value nfcx_iv_get(mrb_state *M, mrb_value obj, const char *name) {
  nfcx_data_box *b = nfcx_data_box_of(obj);
  const struct mrb_data_ivar *s = b != NULL ? nfcx_data_slot(b->t, name) : NULL;
  mrb_value out;
  if (s != NULL) return nfcx_data_iv_get(M, b, s);
  mrbbc_getiv(&out, &obj, name);
  return nfcx_out(out);
}

static inline void nfcx_iv_set(mrb_state *M, mrb_value obj, const char *name, mrb_value v) {
  nfcx_data_box *b = nfcx_data_box_of(obj);
  const struct mrb_data_ivar *s = b != NULL ? nfcx_data_slot(b->t, name) : NULL;
  if (s != NULL) nfcx_data_iv_set(M, b, s, v);
  else mrbbc_setiv(&obj, name, &v);
}

static inline const struct mrb_data_ivar *nfcx_data_slot_sym(const mrb_data_type *t, mrb_sym sym) {
  size_t i;
  if (t == NULL || t->ivars == NULL) return NULL;
  for (i = 0; i < t->ivar_count; i++)
    if (t->ivars[i].sym == sym) return &t->ivars[i];
  return NULL;
}
static inline mrb_value mrb_iv_get(mrb_state *M, mrb_value obj, mrb_sym sym) {
  nfcx_data_box *b = nfcx_data_box_of(obj);
  const struct mrb_data_ivar *s = b != NULL ? nfcx_data_slot_sym(b->t, sym) : NULL;
  mrb_value out;
  if (s != NULL) return nfcx_data_iv_get(M, b, s);
  nfcx_iv_cell *c = nfcx_iv_cell_of(sym);
  mrbbc_getiv_ic(&out, &obj, c->name, c->ic.b);
  return nfcx_out(out);
}
static inline void mrb_iv_set(mrb_state *M, mrb_value obj, mrb_sym sym, mrb_value v) {
  nfcx_data_box *b = nfcx_data_box_of(obj);
  const struct mrb_data_ivar *s = b != NULL ? nfcx_data_slot_sym(b->t, sym) : NULL;
  if (s != NULL) {
    nfcx_data_iv_set(M, b, s, v);
  } else {
    nfcx_iv_cell *c = nfcx_iv_cell_of(sym);
    mrbbc_setiv_ic(&obj, c->name, &v, c->ic.b);
  }
}

/* ---- strings, arrays, hashes, symbols ---- */

static inline mrb_value mrb_str_new_cstr(mrb_state *M, const char *s) { return mrb_str_new(M, s, (mrb_int)strlen(s)); }
static inline mrb_value mrb_str_new_capa(mrb_state *M, mrb_int capa) { (void)capa; return mrb_str_new(M, "", 0); }  /* the capacity is a hint: strings grow */
static inline mrb_value mrb_str_new_static(mrb_state *M, const char *s, size_t n) {
  mrb_value v;
  (void)M;
  mrbbc_str_new_static(&v, s, (long)n);  /* borrowed, as mruby's NOFREE String: the bytes are not copied */
  return nfcx_out(v);
}
#ifndef mrb_str_new_lit
#define mrb_str_new_lit(M, lit) mrb_str_new_static((M), (lit), sizeof(lit) - 1)
#endif
static inline void mrb_str_cat_cstr(mrb_state *M, mrb_value s, const char *c) { mrb_str_buf_cat(M, s, c, strlen(c)); }
static inline void mrb_str_cat(mrb_state *M, mrb_value s, const char *p, mrb_int n) { mrb_str_buf_cat(M, s, p, (size_t)n); }
static inline char *mrb_str_to_cstr(mrb_state *M, mrb_value s) {
  (void)M;
  if (mrb_type(s) != MRB_TT_STRING) nfcx_type_error(s, "String");
  return nfcx_cstr_copy(s);
}
static inline mrb_value mrb_ary_entry(mrb_value ary, mrb_int i) {
  mrb_int n = RARRAY_LEN(ary);
  if (i < 0) i += n;
  if (i < 0 || i >= n) return mrb_nil_value();
  return mrb_ary_ref(NULL, ary, i);
}
static inline mrb_value mrb_hash_fetch(mrb_state *M, mrb_value h, mrb_value key, mrb_value def) {
  long n = mrbbc_hash_size(&h), i;
  (void)M;
  for (i = 0; i < n; i++) {
    mrb_value k;
    mrbbc_hash_key(&k, &h, i);
    nfcx_out(k);
    if (nfcx_eq(k, key)) {
      mrb_value v;
      mrbbc_hash_val(&v, &h, i);
      return nfcx_out(v);
    }
  }
  return def;
}
static inline mrb_sym mrb_intern_static(mrb_state *M, const char *s, size_t n) { return mrb_intern(M, s, n); }
static inline const char *mrb_sym2name(mrb_state *M, mrb_sym s) { (void)M; return nfcx_sym_name(s); }
static inline mrb_bool mrb_respond_to(mrb_state *M, mrb_value v, mrb_sym s) { return mrb_obj_respond_to_sym(M, v, s) != 0; }

/* ---- the fork's ROM method tables (class.h's MRB_MT_ENTRY / MRB_MT_INIT_ROM), with names for the presyms ----
 * The fork's symbol macros name a presym id from its build. Here the same spellings are ids from the generated table, and the
 * suffix forms are "x!", "x?" and "x=". A table source compiles unchanged; its rows are the mrb_mt_entry rows of this layer. */
#define MRB_ERROR_SYM(n) #n
#define MRB_MT_ENTRY(fn, key, flags) { (fn), (key), (uint32_t)(flags) },
#define MRB_MT_INIT_ROM(mrb, cls, entries) nfcx_mt_init_rom((mrb), (cls), (entries), sizeof(entries) / sizeof((entries)[0]))

/* the singleton class of a value: the same class, whose method definitions are singleton methods */
static inline RClass *mrb_singleton_class_ptr(mrb_state *M, mrb_value v) {
  RClass *c = nfcx_class_of_value(v);
  RClass *s = (RClass *)calloc(1, sizeof *s);
  (void)M;
  if (s == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  *s = *c;
  s->next = NULL;
  s->singleton = 1;
  return s;
}

inline void nfcx_mt_shape(const void *row, long *min, long *max) {
  nfcx_arity(((const mrb_mt_entry *)row)->flags & MRB_MT_ASPEC_MASK, min, max);
}
inline const MrbbcRowFormat nfcx_mt_format = {sizeof(mrb_mt_entry), offsetof(mrb_mt_entry, key), nfcx_presym_names,
                                              nfcx_mt_shape};

/* The rows stay in the gem's table (mrbbc_def_rows), as the fork's ROM method tables do, when every key is a presym; a key
 * interned at run time has no name in nfcx_presym_names, so then each row is defined on its own. */
__attribute__((noinline, noclone)) inline void nfcx_mt_init_rom(mrb_state *M, RClass *c, const mrb_mt_entry *rows, size_t n) {
  mrb_value t = nfcx_method_target(c);
  size_t i;
  int presym = 1;
  (void)M;
  for (i = 0; i < n; i++) {
    long min, max;
    nfcx_arity(rows[i].flags & MRB_MT_ASPEC_MASK, &min, &max);
    presym = presym && rows[i].key > 0 && rows[i].key <= NFCX_PRESYM_COUNT;
  }
  if (presym && n > 0) {
    nfcx_native *e = nfcx_native_new(c->singleton ? (uintptr_t)0 : mrbbc_obj_identity(&t), (int)n);
    e->rows = rows;
    mrbbc_def_rows(&t, c->singleton, &nfcx_mt_format, rows, (long)n, MRBBC_NATIVE_ID_BASE + e->first);
    return;
  }
  for (i = 0; i < n; i++)
    nfcx_define(&t, c->singleton, nfcx_sym_name(rows[i].key), rows[i].fn, rows[i].flags & MRB_MT_ASPEC_MASK);
}

static inline mrb_value mrb_bool_value(mrb_bool b) { return b ? mrb_true_value() : mrb_false_value(); }

/* an exception class by its name (MRB_ERROR_SYM): for raising with mrb_raise and mrb_raisef */
static inline RClass *mrb_exc_get_id(mrb_state *M, const char *name) { return mrb_class_get(M, name); }
static inline RClass *mrb_exc_get_id(mrb_state *M, mrb_sym sym) { return mrb_class_get(M, nfcx_sym_name(sym)); }

/* ---- API batch 1 (the names lib.cxx uses most, see the RGSS build's undeclared list) ----
 * The functions
 * that take an mrb_sym have a const char* overload that interns the name. */
static inline mrb_value mrb_symbol_value(const char *name) { return mrb_symbol_value(mrb_intern_cstr(nfcx_M, name)); }
static inline mrb_value mrb_iv_get(mrb_state *M, mrb_value obj, const char *name) { return nfcx_iv_get(M, obj, name); }
static inline void mrb_iv_set(mrb_state *M, mrb_value obj, const char *name, mrb_value v) { nfcx_iv_set(M, obj, name, v); }
static inline mrb_value mrb_obj_iv_get(mrb_state *M, mrb_value obj, const char *name) { return nfcx_iv_get(M, obj, name); }
static inline void mrb_obj_iv_set(mrb_state *M, mrb_value obj, const char *name, mrb_value v) { nfcx_iv_set(M, obj, name, v); }

/* numbers and types */
inline mrb_int mrb_as_int(mrb_state *M, mrb_value v) {
  mrb_int i;
  (void)M;
  if (mrb_type(v) == MRB_TT_FLOAT) {
    /* as mruby converts an Integer argument: a Float is truncated, one outside mrb_int (or NaN) is a RangeError */
    const double d = mrb_float(v), limit = (double)((uint64_t)1 << (sizeof(mrb_int) * 8 - 1));
    if (!(d >= -limit && d < limit)) mrbbc_raise("RangeError", "float out of range of int");
    return (mrb_int)d;
  }
  if (mrb_type(v) != MRB_TT_INTEGER) nfcx_type_error(v, "Integer");
  i = mrb_fixnum(v);
  return i;
}
static inline mrb_value mrb_int_value(mrb_state *M, mrb_int i) { (void)M; return mrb_fixnum_value(i); }
static inline mrb_bool mrb_integer_p(mrb_value v) { return mrb_type(v) == MRB_TT_INTEGER; }
static inline mrb_bool mrb_array_p(mrb_value v) { return mrb_type(v) == MRB_TT_ARRAY; }
static inline mrb_bool mrb_hash_p(mrb_value v) { return mrb_type(v) == MRB_TT_HASH; }
static inline mrb_bool mrb_data_p(mrb_value v) { return mrb_data_check_get_ptr(nfcx_M, v, NULL) != NULL; }
static inline mrb_int mrb_get_argc(mrb_state *M) { (void)M; return nfcx_top_frame()->argc; }
static inline const mrb_value *mrb_get_argv(mrb_state *M) { (void)M; return nfcx_top_frame()->argv; }

/* memory: the C heap (a gem's own buffers) */
static inline void *mrb_malloc(mrb_state *M, size_t n) {
  void *p;
  (void)M;
  p = malloc(n);
  if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  return p;
}
static inline void mrb_free(mrb_state *M, void *p) { (void)M; free(p); }
static inline void mrb_full_gc(mrb_state *M) { (void)M; mrbbc_gc_collect(); }

/* constants of a module, by name (a symbol or a name) */
static inline mrb_value mrb_const_get(mrb_state *M, mrb_value mod, mrb_sym sym) {
  mrb_value out;
  (void)M;
  mrbbc_getmcnst(&out, &mod, nfcx_sym_name(sym));
  return nfcx_out(out);
}
static inline void mrb_const_set(mrb_state *M, mrb_value mod, mrb_sym sym, mrb_value v) {
  (void)M;
  mrbbc_setconst(&mod, nfcx_sym_name(sym), &v);
}
static inline mrb_bool mrb_const_defined(mrb_state *M, mrb_value mod, mrb_sym sym) {
  (void)M;
  return mrbbc_const_defined_at(&mod, nfcx_sym_name(sym)) != 0;
}
/* a class or module by its name as a symbol, and under an outer scope */
static inline RClass *mrb_module_get_id(mrb_state *M, mrb_sym sym) { return mrb_class_get(M, nfcx_sym_name(sym)); }
static inline RClass *mrb_class_get_under_id(mrb_state *M, RClass *outer, const char *name);  /* below */
static inline RClass *mrb_class_get_under_id(mrb_state *M, RClass *outer, mrb_sym sym) {
  mrb_value o, v;
  if (outer == NULL || (outer->builtin && strcmp(outer->name, "Object") == 0)) return mrb_class_get(M, nfcx_sym_name(sym));
  o = nfcx_class_value(outer);
  mrbbc_getmcnst(&v, &o, nfcx_sym_name(sym)); /* (a symbol's name stays, so the lookup is cached) */
  return nfcx_class_of_value(v);
}

/* a call by symbol, with its arguments as an array */
inline mrb_value mrb_funcall_id(mrb_state *M, mrb_value recv, mrb_sym sym, mrb_int argc, ...) {
  mrb_value args[16];
  va_list ap;
  mrb_int i;
  if (argc > 16) mrbbc_raise("ArgumentError", "too many arguments for the compatibility layer");
  va_start(ap, argc);
  for (i = 0; i < argc; i++) args[i] = va_arg(ap, mrb_value);
  va_end(ap);
  return mrb_funcall_argv(M, recv, sym, argc, args);
}

/* name overloads of the symbol functions above (a symbol macro is its name) */
static inline RClass *mrb_module_get_id(mrb_state *M, const char *name) { return mrb_class_get(M, name); }
static inline RClass *mrb_class_get_under_id(mrb_state *M, RClass *outer, const char *name) {
  /* outer's constant (RGSS::Rect): the runtime finds a nested class through its outer only, not by its plain name */
  mrb_value o, v;
  if (outer == NULL || (outer->builtin && strcmp(outer->name, "Object") == 0)) return mrb_class_get(M, name);
  o = nfcx_class_value(outer);
  mrbbc_getmcnst_dyn(&v, &o, name);
  return nfcx_class_of_value(v);
}
static inline mrb_value mrb_const_get(mrb_state *M, mrb_value mod, const char *name) {
  mrb_value out;
  (void)M;
  mrbbc_getmcnst_dyn(&out, &mod, name);
  return nfcx_out(out);
}
static inline void mrb_const_set(mrb_state *M, mrb_value mod, const char *name, mrb_value v) {
  (void)M;
  mrbbc_setconst(&mod, name, &v);
}
static inline mrb_bool mrb_const_defined(mrb_state *M, mrb_value mod, const char *name) {
  (void)M;
  return mrbbc_const_defined_at(&mod, name) != 0;
}
inline mrb_value mrb_funcall_id(mrb_state *M, mrb_value recv, const char *name, mrb_int argc, ...) {
  mrb_value args[16];
  va_list ap;
  mrb_int i;
  if (argc > 16) mrbbc_raise("ArgumentError", "too many arguments for the compatibility layer");
  va_start(ap, argc);
  for (i = 0; i < argc; i++) args[i] = va_arg(ap, mrb_value);
  va_end(ap);
  return mrb_funcall_argv(M, recv, mrb_intern_cstr(M, name), argc, args);
}

/* exceptions: a String is raised as a RuntimeError; an exception object (mrb_exc_new_str, or one a rescue gave) is raised
 * as itself, as Ruby's raise of it */
static inline void mrb_exc_raise(mrb_state *M, mrb_value exc) {
  (void)M;
  if (mrb_type(exc) == MRB_TT_STRING) mrbbc_raise("RuntimeError", RSTRING_PTR(exc));
#ifdef NFCX_MRUBY_CXX_EXCEPTION
  if (mrbbc_tag(&exc) == MRBBC_OBJ && !nfcx_runtime_zone) throw nfcx_cxx_raise(exc);
#endif
  if (mrbbc_tag(&exc) == MRBBC_OBJ) {
    mrb_value none = mrb_nil_value();
    mrbbc_raise_call(&exc, 1, &none);
  }
  mrbbc_raise("TypeError", "exception object expected");
}

/* ---- API batch 3: VM frames, method records and the rest of the first list ----
 * The layer has no VM call stack or debug info, so a context has no frames: a walk of the frames finds nothing, and the
 * caller falls back as it does for a build without -g. A method record reports no C function, so a comparison with a
 * builtin takes the general path. */
typedef struct mrb_irep {
  const uint32_t *iseq;
} mrb_irep;
/* A proc here is only the C function of mrb_proc_new_cfunc_with_env (mruby_host.h) with its environment: fn, and nenv
 * values in env (registered with the collector). */
typedef struct RProc {
  union {
    const mrb_irep *irep;
  } body;
  mrb_func_t fn;
  int nenv;
  mrb_value *env;
} RProc;
#define MRB_PROC_CFUNC_P(p) ((void)(p), 0)
typedef struct mrb_callinfo {
  const RProc *proc;
  const uint32_t *pc;
  mrb_sym mid;
} mrb_callinfo;
static mrb_callinfo nfcx_no_frames[1];
typedef struct mrb_context {
  mrb_callinfo *ci, *cibase, *ciend;
} mrb_context;
static mrb_context nfcx_no_context = {nfcx_no_frames, nfcx_no_frames, nfcx_no_frames + 1};
static inline struct mrb_context *nfcx_context_none(void) { return &nfcx_no_context; }
#define MRB_METHOD_FUNC_FL (1u << 0)
typedef struct mrb_method_t {
  uint32_t flags;
  union {
    mrb_func_t func;
    RProc *proc;  /* MRB_METHOD_FROM_PROC (mruby_host.h): flags without MRB_METHOD_FUNC_FL */
  } as;
} mrb_method_t;
#define MRB_METHOD_FUNC_P(m) (((m).flags & MRB_METHOD_FUNC_FL) != 0)
#define MRB_METHOD_FUNC(m) ((m).as.func)
/* mruby's other names of the two */
#define MRB_METHOD_CFUNC_P(m) MRB_METHOD_FUNC_P(m)
#define MRB_METHOD_CFUNC(m) MRB_METHOD_FUNC(m)
static inline mrb_value nfcx_array_sort_bang(mrb_state *M, mrb_value self) {
  mrb_value blk = mrb_nil_value();
  mrb_value ret = mrb_nil_value();
  mrb_get_args(M, "&", &blk);
  if (mrb_nil_p(blk)) mrbbc_ary_sort_bang(&ret, &self);
  else mrbbc_blk_misc(&ret, &self, &blk, NULL, 0, MRBBC_B_SORT_BANG);
  return nfcx_out(ret);
}
static inline mrb_method_t nfcx_method_search(mrb_state *M, RClass *c, mrb_sym sym) {
  mrb_method_t m;
  const char *name = mrb_sym2name(M, sym);
  m.flags = 0;
  m.as.func = NULL;
  if (!c || !name) return m;
  {
    /* the runtime's lookup: a program method is a Ruby one (a proc), a native one the C function of its registry entry */
    static RProc nfcx_ruby_method;
    mrb_value t = nfcx_method_target(c);
    int id = mrbbc_instance_method_id(&t, name);
    if (id >= MRBBC_NATIVE_ID_BASE && id - MRBBC_NATIVE_ID_BASE < nfcx_native_ids) {
      const nfcx_native *e = nfcx_native_at(id - MRBBC_NATIVE_ID_BASE);
      m.flags = MRB_METHOD_FUNC_FL;
      m.as.func = e->rows != NULL ? e->rows[id - MRBBC_NATIVE_ID_BASE - e->first].fn : e->fn;
      return m;
    }
    if (id >= 0 && id < MRBBC_NATIVE_ID_BASE) {
      m.as.proc = &nfcx_ruby_method;
      return m;
    }
  }
  if (c->builtin && c->name && strcmp(c->name, "Array") == 0 && strcmp(name, "sort!") == 0) {
    m.flags = MRB_METHOD_FUNC_FL;
    m.as.func = nfcx_array_sort_bang;
    return m;
  }
  mrb_value t = nfcx_method_target(c);
  uintptr_t owner = mrbbc_obj_identity(&t);
  for (int i = nfcx_native_n - 1; i >= 0; i--) {
    if (nfcx_natives[i].owner == owner && nfcx_natives[i].name != NULL &&
        strcmp(nfcx_natives[i].name, name) == 0) {
      m.flags = MRB_METHOD_FUNC_FL;
      m.as.func = nfcx_natives[i].fn;
      return m;
    }
  }
  return m;
}
static inline mrb_method_t mrb_method_search_vm(mrb_state *M, RClass **c, mrb_sym sym) {
  return nfcx_method_search(M, c ? *c : NULL, sym);
}
static inline mrb_method_t mrb_method_search_vm(mrb_state *M, RClass *c, mrb_sym sym) {
  return nfcx_method_search(M, c, sym);
}
static inline mrb_method_t mrb_method_search(mrb_state *M, RClass **c, mrb_sym sym) {
  return nfcx_method_search(M, c ? *c : NULL, sym);
}
static inline mrb_method_t mrb_method_search(mrb_state *M, RClass *c, mrb_sym sym) {
  return nfcx_method_search(M, c, sym);
}
#define MRB_SET_INSTANCE_TT(c, tt) ((void)(c), (void)(tt))
/* operator symbols come from the generated table (an operator's name is its method name, e.g. "==") */
static inline mrb_value mrb_undef_value(void) { return mrb_nil_value(); }
#ifndef FALSE
#define FALSE 0
#define TRUE 1
#endif
static inline mrb_int mrb_integer(mrb_value v) { return mrb_as_int(nfcx_M, v); }
static inline mrb_value mrb_cptr_value(mrb_state *M, void *p) {
  mrb_value v;
  (void)M;
  mrbbc_int_new(&v, (long long)(intptr_t)p);
  return nfcx_out(v);
}
static inline mrb_value mrb_format(mrb_state *M, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  (void)M;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return mrb_str_new_cstr(M, buf);
}
/* the position a backtrace line would name: none in this layer (no debug info) */
static inline int mrb_debug_get_position(mrb_state *M, const mrb_irep *irep, uint32_t idx, int32_t *line, const char **file) {
  (void)M; (void)irep; (void)idx; (void)line; (void)file;
  return 0;
}
#define MRB_METHOD_UNDEF_P(m) (((m).flags & 0x2u) != 0)
static inline const char *mrb_sym_name(mrb_state *M, mrb_sym sym) { (void)M; return nfcx_sym_name(sym); }
static inline void *mrb_ptr(mrb_value v) { return mrb_cptr(v); }
static inline const char *mrb_obj_classname(mrb_state *M, mrb_value v) { return mrb_class(M, v)->name; }
static inline mrb_value mrb_obj_as_string(mrb_state *M, mrb_value v) {
  if (mrb_type(v) == MRB_TT_STRING) return v;
  return mrb_funcall(M, v, "to_s", 0);
}
static inline mrb_value mrb_ensure_string_type(mrb_state *M, mrb_value v) {
  if (mrb_type(v) != MRB_TT_STRING) nfcx_type_error(v, "String");
  return mrb_obj_as_string(M, v);
}
static inline mrb_value mrb_obj_dup(mrb_state *M, mrb_value v) { return mrb_funcall(M, v, "dup", 0); }
static inline RClass *mrb_module_get_under_id(mrb_state *M, RClass *outer, mrb_sym sym) { return mrb_class_get_under_id(M, outer, sym); }
static inline mrb_bool mrb_float_p(mrb_value v) { return mrb_type(v) == MRB_TT_FLOAT; }
static inline double mrb_as_float(mrb_state *M, mrb_value v) {
  if (mrb_type(v) == MRB_TT_INTEGER) return (double)mrb_fixnum(v);
  if (mrb_type(v) != MRB_TT_FLOAT) nfcx_type_error(v, "Float");
  (void)M;
  return mrb_float(v);
}

/* ---- the fork's heap and string internals, for the libraries that read them (lcf: mapped files) ----
 * The heap walk calls nothing and the symbol table is empty (the runtime copies a symbol's name): what refers into memory a
 * platform maps is a borrowed String (mrb_str_new_static) or a C data's own pointer, which nfcx_each_borrowed reports. */
#define MRB_EACH_OBJ_OK 0
#define MRB_EACH_OBJ_BREAK 1
typedef struct RString {
  mrb_value value;
  uint32_t flags;
  union {
    struct {
      char *ptr;
      mrb_int len;
    } heap;
  } as;
} RString;
#define RSTR_EMBED_P(s) (((s)->flags & 1u) != 0)
#define RSTR_NOFREE_P(s) (((s)->flags & 2u) != 0)
/* The header of the String: NOFREE when it borrows its bytes (mrbbc_str_borrowed), so a native that keeps a pointer into a
 * mapped file's bytes (lcf's ShortArray view) does so here too; never EMBED. A static copy: read it before the next call. */
static inline RString *mrb_str_ptr(mrb_value v) {
  static RString header;
  const char *p = NULL;
  long n = 0;
  header.value = v;
  header.flags = mrbbc_str_borrowed(&v) ? 2u : 0u;
  mrbbc_str_view(&v, &p, &n);
  header.as.heap.ptr = (char *)p;
  header.as.heap.len = (mrb_int)n;
  return &header;
}
typedef int (*mrb_each_obj_fn)(mrb_state *M, RBasic *obj, void *data);
static inline void mrb_objspace_each_objects(mrb_state *M, mrb_each_obj_fn fn, void *data) { (void)M; (void)fn; (void)data; }
/* BORROWED_WALK (mrbbc_each_borrowed): after a collection, str for each String that borrows its bytes and data for each
 * C data object (its pointer and type), so a native that knows its type finds the bytes it borrows. */
typedef struct nfcx_borrowed_walk {
  void (*str)(const char *p, long n, void *ctx);
  void (*data)(void *ptr, const mrb_data_type *t, void *ctx);
  void *ctx;
} nfcx_borrowed_walk;
static inline void nfcx_borrowed_str(const char *p, long n, void *walk_v) {
  const nfcx_borrowed_walk *w = (const nfcx_borrowed_walk *)walk_v;
  if (w->str != NULL) w->str(p, n, w->ctx);
}
static inline void nfcx_borrowed_box(void *box_v, void *walk_v) {
  const nfcx_data_box *b = (const nfcx_data_box *)box_v;
  const nfcx_borrowed_walk *w = (const nfcx_borrowed_walk *)walk_v;
  if (w->data != NULL) w->data(*b->slot, b->t, w->ctx);
}
static inline void nfcx_each_borrowed(mrb_state *M, void (*str)(const char *p, long n, void *ctx),
                                      void (*data)(void *ptr, const mrb_data_type *t, void *ctx), void *ctx) {
  nfcx_borrowed_walk w = {str, data, ctx};
  (void)M;
  mrbbc_each_borrowed(nfcx_borrowed_str, &nfcx_data_domain_tag, nfcx_borrowed_box, &w);
}

/* ---- the collector's type counts and the value-type names (profiler.cxx) ----
 * mrb_gc_type_counts gives each mrb_vtype its live and ever-allocated counts, from the runtime's collector. The table of names
 * is in mruby's order, so MRB_VTYPE_FOREACH lists them as the profiler expects. */
#define MRB_TT_MAXDEFINE 13
#define MRB_VTYPE_FOREACH(f)                  \
  f(MRB_TT_FALSE, FALSE_T, "FalseClass")      \
  f(MRB_TT_TRUE, TRUE_T, "TrueClass")         \
  f(MRB_TT_SYMBOL, SYMBOL_T, "Symbol")        \
  f(MRB_TT_INTEGER, INTEGER_T, "Integer")     \
  f(MRB_TT_STRING, STRING_T, "String")        \
  f(MRB_TT_ARRAY, ARRAY_T, "Array")           \
  f(MRB_TT_HASH, HASH_T, "Hash")              \
  f(MRB_TT_OBJECT, OBJECT_T, "Object")        \
  f(MRB_TT_CLASS, CLASS_T, "Class")           \
  f(MRB_TT_MODULE, MODULE_T, "Module")        \
  f(MRB_TT_PROC, PROC_T, "Proc")              \
  f(MRB_TT_DATA, DATA_T, "Data")              \
  f(MRB_TT_FLOAT, FLOAT_T, "Float")
void mrbbc_gc_type_counts(size_t *live, size_t *allocs);
static inline void mrb_gc_type_counts(mrb_state *M, size_t live[MRB_TT_MAXDEFINE], size_t allocs[MRB_TT_MAXDEFINE]) {
  (void)M;
  mrbbc_gc_type_counts(live, allocs);
}
/* the string's bytes as a C string: the caller copies at once (this layer does not free it) */
static inline const char *mrb_string_value_cstr(mrb_state *M, mrb_value *v) {
  if (mrb_type(*v) != MRB_TT_STRING) nfcx_type_error(*v, "String");
  (void)M;
  return nfcx_cstr_copy(*v);
}

/* ---- typed natives (C++ only; C units do not see this section) ----
 * NFCX_TYPED_NATIVE(name, (int64_t a, double b, bool c)) { body } defines nfcx_typed_name(M, self, a, b, c) as the body, and
 * name(M, self), the boxed wrapper: its mrb_get_args format is derived from the parameter types (i, f, b) and the body is
 * called with the values read. NFCX_TYPED_NATIVE0(name) is the form without parameters. nfcx::direct<&nfcx_typed_name>(M,
 * self, a, b, c) runs the same body on native values. Parameter types are int64_t, double and bool only: any other is a
 * static_assert (see typed_param). */
#if defined(__cplusplus) && __cplusplus >= 201703L  /* auto template parameters: C++17 only */
#define NFCX_UNPAREN(...) __VA_ARGS__
#define NFCX_COMMA ,
#define NFCX_TYPED_NATIVE_IMPL(name, comma, plist)                                                      \
  mrb_value name(mrb_state *M, mrb_value self);                                                          \
  mrb_value nfcx_typed_##name(mrb_state *M, mrb_value self comma plist);                                 \
  mrb_value name(mrb_state *M, mrb_value self) { return nfcx::boxed<&nfcx_typed_##name>(M, self); }     \
  mrb_value nfcx_typed_##name(mrb_state *M, mrb_value self comma plist)
#define NFCX_TYPED_NATIVE(name, params) NFCX_TYPED_NATIVE_IMPL(name, NFCX_COMMA, NFCX_UNPAREN params)
#define NFCX_TYPED_NATIVE0(name) NFCX_TYPED_NATIVE_IMPL(name, , )

/* The registered form: NFCX_TYPED_NATIVE_IN(name, "Owner", "method", (int64_t a)) { body } also defines nfcx_typed_decl_name, the
 * Ruby owner and method names. gen_typed_natives.rb reads these declarations from the sources into the table the lowerer takes
 * (--typed-natives). The C name comes first because a string literal cannot name a C symbol. */
struct nfcx_typed_decl {
  const char *owner;
  const char *method;
};
#define NFCX_TYPED_NATIVE_IN(name, owner, method, params)           \
  inline constexpr nfcx_typed_decl nfcx_typed_decl_##name = {owner, method}; \
  NFCX_TYPED_NATIVE(name, params)

namespace nfcx {

/* one argument's storage: mrb_get_args writes it through the pointer of its spec's type */
union typed_slot {
  mrb_int i;
  double f;
  mrb_bool b;
};

/* a parameter type's spec and its slot pointer and value; the primary template rejects every other type */
template <typename T>
struct typed_param {
  static_assert(sizeof(T) == 0, "NFCX_TYPED_NATIVE: a parameter must be int64_t (i), double (f) or bool (b)");
};
template <>
struct typed_param<int64_t> {
  static constexpr char spec = 'i';
  static mrb_int *ptr(typed_slot &s) { return &s.i; }
  static int64_t value(const typed_slot &s) { return s.i; }
};
template <>
struct typed_param<double> {
  static constexpr char spec = 'f';
  static double *ptr(typed_slot &s) { return &s.f; }
  static double value(const typed_slot &s) { return s.f; }
};
template <>
struct typed_param<bool> {
  static constexpr char spec = 'b';
  static mrb_bool *ptr(typed_slot &s) { return &s.b; }
  static bool value(const typed_slot &s) { return s.b; }
};

template <typename... Ts>
struct typed_list {
  static constexpr unsigned size = sizeof...(Ts);
  static constexpr char fmt[sizeof...(Ts) + 1] = {typed_param<Ts>::spec..., '\0'};
};

/* the parameter list of a body: mrb_value (*)(mrb_state *, mrb_value, Ts...) */
template <typename Fn>
struct typed_sig {
  static_assert(sizeof(Fn) == 0, "NFCX_TYPED_NATIVE: a body is mrb_value (mrb_state *, mrb_value, parameters...)");
};
template <typename... Ts>
struct typed_sig<mrb_value (*)(mrb_state *, mrb_value, Ts...)> {
  using list = typed_list<Ts...>;
};
template <auto Fn>
using typed_list_of = typename typed_sig<decltype(Fn)>::list;

template <unsigned... I>
struct typed_seq {};
template <unsigned N, unsigned... I>
struct typed_iota : typed_iota<N - 1, N - 1, I...> {};
template <unsigned... I>
struct typed_iota<0, I...> {
  using type = typed_seq<I...>;
};

template <auto Fn, unsigned... I, typename... Ts>
mrb_value typed_call_boxed(mrb_state *M, mrb_value self, typed_seq<I...>, typed_list<Ts...>) {
  typed_slot s[sizeof...(Ts) + 1] = {};
  (void)s;
  /* the format is typed_list's: a count or type mismatch raises as mrb_get_args does */
  mrb_get_args(M, typed_list<Ts...>::fmt, typed_param<Ts>::ptr(s[I])...);
  return Fn(M, self, typed_param<Ts>::value(s[I])...);
}

template <auto Fn>
mrb_value boxed(mrb_state *M, mrb_value self) {
  using L = typed_list_of<Fn>;
  return typed_call_boxed<Fn>(M, self, typename typed_iota<L::size>::type{}, L{});
}

template <typename A, typename B>
struct typed_same {
  static constexpr bool value = false;
};
template <typename A>
struct typed_same<A, A> {
  static constexpr bool value = true;
};
template <typename L1, typename L2>
struct typed_same_list {
  static constexpr bool value = false;
};
template <typename... Ts>
struct typed_same_list<typed_list<Ts...>, typed_list<Ts...>> {
  static constexpr bool value = true;
};

/* the body called with native values, no boxing; the arguments must have the body's parameter types exactly */
template <auto Fn, typename... A>
mrb_value direct(mrb_state *M, mrb_value self, A... args) {
  static_assert(typed_same_list<typed_list_of<Fn>, typed_list<A...>>::value,
                "nfcx::direct: the arguments must have the body's parameter types exactly (int64_t, double, bool)");
  return Fn(M, self, args...);
}

}  // namespace nfcx
#endif /* typed natives: C++17 */

#endif
