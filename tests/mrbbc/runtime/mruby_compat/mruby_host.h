/* The embedding side of the compatibility layer (included from mruby.h): what a host that runs Ruby source calls (nfcpoly's
 * Ruby language, lib/poly/nfcpoly_rb.cpp): a state, source loaded at run time, exception objects made and raised from C,
 * and methods defined from a C function with an environment (a proc).
 *
 * The layer has no compiler: mrb_load_nstring_cxt runs source through nfcx_load_hook, which the host installs (an nfcast-rb
 * World, lib/ast/rb/nfcast_rb_mruby.hpp). Without it a load raises NotImplementedError.
 *
 * Not here: finalizers at mrb_close (the runtime's objects outlive the state: a C data's dfree runs when the collector frees
 * it, not at close), and a VM to unwind: a raise is the runtime's longjmp, so C++ frames between the raise and its handler
 * are not unwound (mruby built as C++ throws instead). A host whose C++ keeps a try stack that a longjmp must not cross (EDG's
 * setjmp-based exceptions: nfcxx) defines NFCX_MRUBY_CXX_EXCEPTION: then a raise in C++ code is a C++ exception
 * (nfcx_cxx_raise, mruby.h), and the runtime's longjmp stays inside the runtime's protected calls (nfcx_raise_cxx below). */
#ifndef NFCX_MRUBY_HOST_H
#define NFCX_MRUBY_HOST_H

#include <stdlib.h>
#include <string.h>

#define MRB_TT_CDATA MRB_TT_DATA
#ifndef mrb_noreturn
#define mrb_noreturn [[noreturn]]
#endif

/* ---- values ---- */
static inline mrb_bool mrb_true_p(mrb_value v) { return mrbbc_tag(&v) == MRBBC_TRUE; }
static inline mrb_bool mrb_false_p(mrb_value v) { return mrbbc_tag(&v) == MRBBC_FALSE; }
/* a value the collector does not own (nil, false, true, an Integer, a Symbol): registering it is not needed */
static inline mrb_bool mrb_immediate_p(mrb_value v) {
  switch (mrbbc_tag(&v)) {
    case MRBBC_NIL: case MRBBC_FALSE: case MRBBC_TRUE: case MRBBC_INT: case MRBBC_SYM: return 1;
    default: return 0;
  }
}

/* ---- the state ---- */
/* Object stands for Kernel: a function defined on it is every object's method, as Kernel's are */
static inline mrb_state *mrb_open(void) {
  mrb_state *M = mrb_open_core();
  if (M) M->kernel_module = M->object_class;
  return M;
}
/* main, the self of the top level */
static inline mrb_value mrb_top_self(mrb_state *M) {
  mrb_value v;
  (void)M;
  mrbbc_main_object(&v);
  return v;
}
/* The state goes; the runtime and what it holds stay (one runtime per process). */
inline void (*nfcx_close_hook)(mrb_state *M) = NULL;
static inline void mrb_close(mrb_state *M) {
  if (M == NULL) return;
  if (nfcx_close_hook != NULL) nfcx_close_hook(M);
  if (M->exc != NULL) {
    mrb_value e = M->exc->v;
    mrbbc_gc_unregister(&e);
  }
  if (nfcx_M == M) nfcx_M = NULL;
  free(M);
}

/* ---- exceptions ---- */
static inline RClass *mrb_exc_get(mrb_state *M, const char *name) { return mrb_class_get(M, name); }
/* an exception of class c with the message str: the object a rescue of it gives */
static inline mrb_value mrb_exc_new_str(mrb_state *M, RClass *c, mrb_value str) {
  MrbbcCallError e;
  mrb_value obj;
  (void)M;
  memset(&e, 0, sizeof e);
  snprintf(e.kind, sizeof e.kind, "%s", c->name);
  e.exception = mrb_nil_value();
  mrbbc_rescue_class(&obj, &e);
  if (mrbbc_tag(&obj) != MRBBC_OBJ) {
    snprintf(e.kind, sizeof e.kind, "%s", "RuntimeError");
    e.exception = mrb_nil_value();
    mrbbc_rescue_class(&obj, &e);
  }
  mrbbc_arena_keep(&obj);  /* (held across the ivar's allocation) */
  mrbbc_setiv(&obj, "mesg", &str);
  return obj;
}
static inline mrb_value mrb_exc_new(mrb_state *M, RClass *c, const char *p, mrb_int n) {
  return mrb_exc_new_str(M, c, mrb_str_new(M, p, n));
}
/* M->exc as mruby sets it: the box of the pending exception, which the collector keeps */
static inline void nfcx_set_exc(mrb_state *M, mrb_value exc) {
  if (M->exc != NULL) {
    mrb_value old = M->exc->v;
    mrbbc_gc_unregister(&old);
    if (mrbbc_tag(&exc) == MRBBC_NIL) {
      free(M->exc);
      M->exc = NULL;
      return;
    }
  } else {
    if (mrbbc_tag(&exc) == MRBBC_NIL) return;
    M->exc = (RObject *)calloc(1, sizeof *M->exc);
    if (M->exc == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  M->exc->v = exc;
  mrbbc_gc_register(&exc);
}
static inline void mrb_obj_iv_set(mrb_state *M, RObject *o, mrb_sym sym, mrb_value v) {
  mrb_iv_set(M, o->v, nfcx_sym_name(sym), v);
}

/* ---- loading source ---- */
typedef struct mrb_ccontext {
  int capture_errors;
  int lineno;
  char *filename;
} mrb_ccontext;
typedef mrb_ccontext mrbc_context;
static inline mrb_ccontext *mrb_ccontext_new(mrb_state *M) {
  mrb_ccontext *c = (mrb_ccontext *)calloc(1, sizeof *c);
  (void)M;
  if (c == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  c->lineno = 1;
  return c;
}
static inline void mrb_ccontext_free(mrb_state *M, mrb_ccontext *c) {
  (void)M;
  if (c == NULL) return;
  free(c->filename);
  free(c);
}
static inline const char *mrb_ccontext_filename(mrb_state *M, mrb_ccontext *c, const char *name) {
  (void)M;
  free(c->filename);
  c->filename = NULL;
  if (name != NULL) {
    c->filename = (char *)malloc(strlen(name) + 1);
    if (c->filename == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    strcpy(c->filename, name);
  }
  return c->filename;
}
/* The host's load: compile and run the source; true with its value, false with the exception in *exc (an exception
 * object: SyntaxError for source that does not parse). It does not raise. */
typedef bool (*nfcx_load_hook_fn)(mrb_state *M, const char *src, size_t len, const char *filename, mrb_value *ret,
                                  mrb_value *exc);
inline nfcx_load_hook_fn nfcx_load_hook = NULL;
/* As mruby's: the value of the source's last expression; an error leaves nil and sets M->exc (a later load clears it). */
static inline mrb_value mrb_load_nstring_cxt(mrb_state *M, const char *s, size_t len, mrb_ccontext *c) {
  mrb_value ret = mrb_nil_value(), exc = mrb_nil_value();
  if (nfcx_load_hook == NULL) mrbbc_raise("NotImplementedError", "no compiler is installed to load Ruby source (nfcx_load_hook)");
  nfcx_set_exc(M, mrb_nil_value());
  if (nfcx_load_hook(M, s, len, c && c->filename ? c->filename : "-", &ret, &exc)) return ret;
  nfcx_set_exc(M, exc);
  return mrb_nil_value();
}
static inline mrb_value mrb_load_nstring(mrb_state *M, const char *s, size_t len) { return mrb_load_nstring_cxt(M, s, len, NULL); }
static inline mrb_value mrb_load_string_cxt(mrb_state *M, const char *s, mrb_ccontext *c) {
  return mrb_load_nstring_cxt(M, s, strlen(s), c);
}
static inline mrb_value mrb_load_string(mrb_state *M, const char *s) { return mrb_load_nstring_cxt(M, s, strlen(s), NULL); }

/* ---- methods from a C function with an environment ---- */
static inline RProc *mrb_proc_new_cfunc_with_env(mrb_state *M, mrb_func_t fn, mrb_int argc, const mrb_value *argv) {
  RProc *p = (RProc *)calloc(1, sizeof *p);
  (void)M;
  if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  p->fn = fn;
  p->nenv = (int)argc;
  if (argc > 0) {
    p->env = (mrb_value *)calloc((size_t)argc, sizeof *p->env);
    if (p->env == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    for (mrb_int i = 0; i < argc; i++) {
      p->env[i] = argv[i];
      mrbbc_gc_register(&p->env[i]);  /* a proc lives as long as the method: its values with it */
    }
  }
  return p;
}
static inline RProc *mrb_proc_new_cfunc(mrb_state *M, mrb_func_t fn) { return mrb_proc_new_cfunc_with_env(M, fn, 0, NULL); }
/* the environment of the running method's proc */
static inline mrb_value mrb_proc_cfunc_env_get(mrb_state *M, mrb_int i) {
  RProc *p = nfcx_top_frame()->proc;
  (void)M;
  if (p == NULL) mrbbc_raise("TypeError", "Can't get cfunc env from non-cfunc proc");
  if (i < 0 || i >= p->nenv) mrbbc_raise("IndexError", "Env index out of range");
  return p->env[i];
}
#define MRB_METHOD_FROM_PROC(m, pr) ((m).flags = 0, (m).as.proc = (pr))
#define MRB_METHOD_FROM_FUNC(m, fn) ((m).flags = MRB_METHOD_FUNC_FL, (m).as.func = (fn))
#define MRB_METHOD_PROC_P(m) (!MRB_METHOD_FUNC_P(m))
#define MRB_METHOD_PROC(m) ((m).as.proc)
/* a method of a C function, or of a proc's (its environment then reads with mrb_proc_cfunc_env_get). It takes any arguments,
 * as mruby's method of a proc does: the function checks them. */
static inline void mrb_define_method_raw(mrb_state *M, RClass *c, mrb_sym mid, mrb_method_t m) {
  mrb_value t = nfcx_method_target(c);
  const char *name = nfcx_sym_name(mid);
  (void)M;
  if (MRB_METHOD_FUNC_P(m)) {
    nfcx_define(&t, c->singleton, name, m.as.func, MRB_ARGS_ANY());
    return;
  }
  if (m.as.proc == NULL || m.as.proc->fn == NULL) mrbbc_raise("NotImplementedError", "a method of a proc with no C function");
  nfcx_define(&t, c->singleton, name, m.as.proc->fn, MRB_ARGS_ANY());
  nfcx_natives[nfcx_native_n - 1].proc = m.as.proc;
}

#ifdef NFCX_MRUBY_CXX_EXCEPTION
/* the layer's raise in C++ code (mruby.h, NFCX_MRUBY_CXX_EXCEPTION): the runtime makes the exception object (its raise,
 * caught at once), and the object is thrown */
struct nfcx_raise_job {
  const char *cls, *msg;
};
static inline void nfcx_raise_body(void *p) {
  struct nfcx_raise_job *j = (struct nfcx_raise_job *)p;
  (mrbbc_raise)(j->cls, j->msg);
}
[[noreturn]] inline void nfcx_raise_cxx(const char *cls, const char *msg) {
  struct nfcx_raise_job j = {cls, msg};
  MrbbcCallError err;
  if (nfcx_runtime_zone) (mrbbc_raise)(cls, msg);
  memset(&err, 0, sizeof err);
  nfcx_runtime_zone = 1;
  mrbbc_protect(nfcx_raise_body, &j, &err);
  nfcx_runtime_zone = 0;
  throw nfcx_cxx_raise(nfcx_error_object(nfcx_M, &err));
}
#endif

#endif
