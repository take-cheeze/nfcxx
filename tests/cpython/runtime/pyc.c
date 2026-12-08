/* The runtime of the CPython frontend (tools/cpython/cpy_lower.cpp): each opcode's semantics over the CPython C API, as
 * CPython 3.13's bytecodes.c and ceval.c give them, for the code that cpy_lower compiles. libpython supplies the objects,
 * the C API and the extension modules (numpy's included); this file supplies the frame, the calls of compiled functions
 * (argument binding as ceval.c's initialize_locals), generators (each runs on a stack of its own), class bodies, and the
 * importer that runs compiled modules (pyc_import.c).
 *
 * A frame (PycFrame) holds the fast locals, cells and free variables (co_localsplus), then the operand stack. A compiled
 * body calls pyc_op_NAME(frame, oparg) per instruction: 0 is success, and -1 means an exception is set and the body goes
 * to the handler of the instruction's exception-table entry (pyc_enter_handler) or returns NULL. */
#define PY_SSIZE_T_CLEAN
#include "pyc.h"

#include <marshal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

/* ---- the parts of libpython that are not in its public headers (Include/internal, 3.13) ---- */

typedef PyObject *(*pyc_intrinsic1)(PyThreadState *, PyObject *);
typedef PyObject *(*pyc_intrinsic2)(PyThreadState *, PyObject *, PyObject *);
typedef struct {
  pyc_intrinsic1 func;
  const char *name;
} pyc_intrinsic1_info;
typedef struct {
  pyc_intrinsic2 func;
  const char *name;
} pyc_intrinsic2_info;
typedef PyObject *(*pyc_conversion)(PyObject *);
extern const binaryfunc _PyEval_BinaryOps[];
extern const pyc_intrinsic1_info _PyIntrinsics_UnaryFunctions[];
extern const pyc_intrinsic2_info _PyIntrinsics_BinaryFunctions[];
extern const pyc_conversion _PyEval_ConversionFuncs[];
extern int _PyEval_UnpackIterable(PyThreadState *, PyObject *, int, int, PyObject **);
extern void _PyEval_FormatExcCheckArg(PyThreadState *, PyObject *, const char *, PyObject *);
extern void _PyEval_FormatExcUnbound(PyThreadState *, PyCodeObject *, int);
extern void _PyEval_FormatKwargsError(PyThreadState *, PyObject *, PyObject *);
extern void _PyEval_FormatAwaitableError(PyThreadState *, PyTypeObject *, int);
extern PyObject *_PyEval_MatchClass(PyThreadState *, PyObject *, PyObject *, Py_ssize_t, PyObject *);
extern PyObject *_PyEval_MatchKeys(PyThreadState *, PyObject *, PyObject *);
extern int _PyEval_CheckExceptTypeValid(PyThreadState *, PyObject *);
extern int _PyEval_CheckExceptStarTypeValid(PyThreadState *, PyObject *);
extern int _PyDict_MergeEx(PyObject *, PyObject *, int);
extern PyObject *_PyObject_LookupSpecial(PyObject *, PyObject *);
extern PyObject *_PyCoro_GetAwaitableIter(PyObject *);
extern PyObject *_PyObject_FunctionStr(PyObject *);
extern int _PyGen_SetStopIterationValue(PyObject *);
extern int _PySet_Update(PyObject *, PyObject *);
extern PyObject *_PyUnicode_JoinArray(PyObject *, PyObject *const *, Py_ssize_t);
extern int _PyGen_FetchStopIterationValue(PyObject **);
extern PyObject *_PyDict_NewPresized(Py_ssize_t);

/* The intrinsics (Include/internal/pycore_intrinsics.h). */
enum {
  INTRINSIC_IMPORT_STAR = 2,
  INTRINSIC_STOPITERATION_ERROR = 3,
  INTRINSIC_ASYNC_GEN_WRAP = 4,
};
/* The places a FORMAT/COMPARE/... argument packs its fields (Include/internal/pycore_opcode_utils.h). */
#define PYC_FVS_HAVE_SPEC 4


/* Interned names (CPython has _Py_ID for these, which is internal). */
static PyObject *pyc_id___aenter__;
static PyObject *pyc_id___aexit__;
static PyObject *pyc_id___all__;
static PyObject *pyc_id___annotations__;
static PyObject *pyc_id___build_class__;
static PyObject *pyc_id___dict__;
static PyObject *pyc_id___enter__;
static PyObject *pyc_id___exit__;
static PyObject *pyc_id___file__;
static PyObject *pyc_id___import__;
static PyObject *pyc_id___mro_entries__;
static PyObject *pyc_id___name__;
static PyObject *pyc_id___prepare__;
static PyObject *pyc_id_metaclass;
#define PYC_ID(name) (pyc_id_##name ? pyc_id_##name : (pyc_id_##name = PyUnicode_InternFromString(#name)))

static PyThreadState *ts(void) { return PyThreadState_Get(); }

/* A frame runs linked into the thread's frames, as an interpreted one (pyc_frame.c). */
static void enter(PycFrame *f) { pyc_frame_link(f); }
static void leave(PycFrame *f) { pyc_frame_unlink(f); }

/* ---- the frame ---- */

static PycFrame *frame_new(PyCodeObject *co, PyObject *func, PyObject *globals, PyObject *builtins, PyObject *locals) {
  Py_ssize_t n = co->co_nlocalsplus + co->co_stacksize;
  PycFrame *f = PyMem_Calloc(1, sizeof(PycFrame) + (size_t)n * sizeof(PyObject *));
  if (!f) {
    PyErr_NoMemory();
    return NULL;
  }
  f->code = (PyCodeObject *)Py_NewRef(co);
  f->func = Py_XNewRef(func);
  f->globals = Py_NewRef(globals);
  f->builtins = Py_NewRef(builtins);
  f->locals = Py_XNewRef(locals);
  f->consts = co->co_consts;
  f->names = co->co_names;
  f->nlocalsplus = (int)co->co_nlocalsplus;
  f->sp = f->slots + co->co_nlocalsplus;
  pyc_frame_init(f);
  return f;
}

static void frame_free(PycFrame *f) {
  pyc_frame_finish(f);   /* (a frame object of it that is still held takes the locals) */
  for (PyObject **p = f->slots; p < f->sp; ++p) Py_XDECREF(*p);
  Py_DECREF(f->code);
  Py_XDECREF(f->func);
  Py_DECREF(f->globals);
  Py_DECREF(f->builtins);
  Py_XDECREF(f->locals);
  PyMem_Free(f);
}

#define PUSH(v)                 \
  do {                          \
    PyObject *pyc_v_ = (v);     \
    *f->sp++ = pyc_v_;          \
  } while (0)
#define POP() (*--f->sp)
#define TOP() (f->sp[-1])
#define PEEK(n) (f->sp[-(n)])
#define NAME(i) PyTuple_GET_ITEM(f->names, (i))
#define LOCAL(i) (f->slots[(i)])

PyObject *pyc_pop(PycFrame *f) { return POP(); }
PyObject *pyc_const(PycFrame *f, int i) { return Py_NewRef(PyTuple_GET_ITEM(f->consts, i)); }

/* The builtins of a globals dict: its __builtins__ (a module or a dict), or the interpreter's. */
static PyObject *builtins_of(PyObject *globals) {
  PyObject *b = PyDict_GetItemString(globals, "__builtins__");
  if (b && PyModule_Check(b)) b = PyModule_GetDict(b);
  if (!b || !PyDict_Check(b)) b = PyEval_GetBuiltins();
  return b;
}

/* An exception-table handler: the stack is cut to DEPTH, then the offset (when LASTI) and the exception are pushed. */
int pyc_enter_handler(PycFrame *f, int depth, int lasti) {
  PyObject **base = f->slots + f->nlocalsplus + depth;
  while (f->sp > base) Py_XDECREF(POP());
  if (lasti) PUSH(PyLong_FromLong(0));
  PyObject *exc = PyErr_GetRaisedException();
  PUSH(exc);
  return 0;
}

/* The traceback entry of the frame for the exception that an instruction (at byte offset OFF) raised, as CPython adds
 * one per frame the exception passes through: a frame object of the code, the offset, and its line. */
int pyc_traceback(PycFrame *f, int off) {
  if (PyErr_Occurred()) pyc_frame_traceback(f, off);
  return 0;
}

/* ---- calls of compiled functions ---- */

static PyObject *pending_locals;   /* the namespace of the class body that pyc_build_class is about to run */

static int format_missing(const char *kind, PyCodeObject *co, PyObject *names, PyObject *qualname) {
  (void)co;
  Py_ssize_t len = PyList_GET_SIZE(names);
  PyObject *name_str = NULL;
  if (len == 1) {
    name_str = Py_NewRef(PyList_GET_ITEM(names, 0));
  } else if (len == 2) {
    name_str = PyUnicode_FromFormat("%U and %U", PyList_GET_ITEM(names, 0), PyList_GET_ITEM(names, 1));
  } else {
    PyObject *tail = PyUnicode_FromFormat("%U, %U, and %U", PyList_GET_ITEM(names, len - 3),
                                          PyList_GET_ITEM(names, len - 2), PyList_GET_ITEM(names, len - 1));
    if (!tail) return -1;
    if (PyList_SetSlice(names, len - 3, len, NULL) < 0 || PyList_Append(names, tail) < 0) {
      Py_DECREF(tail);
      return -1;
    }
    Py_DECREF(tail);
    PyObject *comma = PyUnicode_FromString(", ");
    if (!comma) return -1;
    name_str = PyUnicode_Join(comma, names);
    Py_DECREF(comma);
  }
  if (!name_str) return -1;
  PyErr_Format(PyExc_TypeError, "%U() missing %i required %s argument%s: %U", qualname, (int)len, kind,
               len == 1 ? "" : "s", name_str);
  Py_DECREF(name_str);
  return -1;
}

static int missing_arguments(PyCodeObject *co, Py_ssize_t missing, Py_ssize_t defcount, PyObject **localsplus,
                             PyObject *qualname) {
  int positional = defcount != -1;
  Py_ssize_t start, end;
  if (positional) {
    start = 0;
    end = co->co_argcount - defcount;
  } else {
    start = co->co_argcount;
    end = start + co->co_kwonlyargcount;
  }
  PyObject *names = PyList_New(missing);
  if (!names) return -1;
  Py_ssize_t j = 0;
  for (Py_ssize_t i = start; i < end; i++) {
    if (localsplus[i] == NULL) {
      PyObject *name = PyObject_Repr(PyTuple_GET_ITEM(co->co_localsplusnames, i));
      if (!name) {
        Py_DECREF(names);
        return -1;
      }
      PyList_SET_ITEM(names, j++, name);
    }
  }
  format_missing(positional ? "positional" : "keyword-only", co, names, qualname);
  Py_DECREF(names);
  return -1;
}

static int too_many_positional(PyCodeObject *co, Py_ssize_t given, PyObject *defaults, PyObject **localsplus,
                               PyObject *qualname) {
  Py_ssize_t kwonly_given = 0;
  Py_ssize_t argc = co->co_argcount;
  for (Py_ssize_t i = argc; i < argc + co->co_kwonlyargcount; i++) {
    if (localsplus[i] != NULL) kwonly_given++;
  }
  Py_ssize_t defcount = defaults == NULL ? 0 : PyTuple_GET_SIZE(defaults);
  int plural;
  PyObject *sig, *kwonly_sig;
  if (defcount) {
    plural = 1;
    sig = PyUnicode_FromFormat("from %zd to %zd", argc - defcount, argc);
  } else {
    plural = argc != 1;
    sig = PyUnicode_FromFormat("%zd", argc);
  }
  if (!sig) return -1;
  if (kwonly_given) {
    kwonly_sig = PyUnicode_FromFormat(" positional argument%s (and %zd keyword-only argument%s)", given != 1 ? "s" : "",
                                      kwonly_given, kwonly_given != 1 ? "s" : "");
  } else {
    kwonly_sig = PyUnicode_FromString("");
  }
  if (!kwonly_sig) {
    Py_DECREF(sig);
    return -1;
  }
  PyErr_Format(PyExc_TypeError, "%U() takes %U positional argument%s but %zd%U %s given", qualname, sig,
               plural ? "s" : "", given, kwonly_sig, given == 1 && !kwonly_given ? "was" : "were");
  Py_DECREF(sig);
  Py_DECREF(kwonly_sig);
  return -1;
}

static int positional_only_passed_as_keyword(PyCodeObject *co, PyObject *const *kwnames, Py_ssize_t kwcount,
                                             PyObject *qualname) {
  int conflicts = 0;
  PyObject *names = PyList_New(0);
  if (!names) return -1;
  for (int k = 0; k < co->co_posonlyargcount; k++) {
    PyObject *posonly = PyTuple_GET_ITEM(co->co_localsplusnames, k);
    for (Py_ssize_t k2 = 0; k2 < kwcount; k2++) {
      int cmp = kwnames[k2] == posonly ? 1 : PyObject_RichCompareBool(posonly, kwnames[k2], Py_EQ);
      if (cmp < 0 || (cmp > 0 && PyList_Append(names, posonly) < 0)) {
        Py_DECREF(names);
        return -1;
      }
      if (cmp > 0) conflicts++;
    }
  }
  if (conflicts) {
    PyObject *comma = PyUnicode_FromString(", ");
    PyObject *joined = comma ? PyUnicode_Join(comma, names) : NULL;
    Py_XDECREF(comma);
    if (joined) {
      PyErr_Format(PyExc_TypeError, "%U() got some positional-only arguments passed as keyword arguments: '%U'", qualname,
                   joined);
      Py_DECREF(joined);
    }
    Py_DECREF(names);
    return 1;
  }
  Py_DECREF(names);
  return 0;
}

/* ceval.c's initialize_locals: the arguments into the frame's fast locals. */
static int bind(PycFrame *f, PyFunctionObject *func, PyCodeObject *co, PyObject *const *args, Py_ssize_t argcount,
                PyObject *kwnames) {
  PyObject **localsplus = f->slots;
  Py_ssize_t total_args = co->co_argcount + co->co_kwonlyargcount;
  PyObject *kwdict = NULL;
  if (co->co_flags & CO_VARKEYWORDS) {
    kwdict = PyDict_New();
    if (!kwdict) return -1;
    Py_ssize_t i = total_args + ((co->co_flags & CO_VARARGS) ? 1 : 0);
    localsplus[i] = kwdict;
  }
  Py_ssize_t n = argcount > co->co_argcount ? co->co_argcount : argcount;
  for (Py_ssize_t j = 0; j < n; j++) localsplus[j] = Py_NewRef(args[j]);
  if (co->co_flags & CO_VARARGS) {
    PyObject *u = PyTuple_New(argcount - n);
    if (!u) return -1;
    for (Py_ssize_t j = n; j < argcount; j++) PyTuple_SET_ITEM(u, j - n, Py_NewRef(args[j]));
    localsplus[total_args] = u;
  }
  if (kwnames) {
    Py_ssize_t kwcount = PyTuple_GET_SIZE(kwnames);
    for (Py_ssize_t i = 0; i < kwcount; i++) {
      PyObject *keyword = PyTuple_GET_ITEM(kwnames, i);
      PyObject *value = args[argcount + i];
      if (!PyUnicode_Check(keyword)) {
        PyErr_Format(PyExc_TypeError, "%U() keywords must be strings", func->func_qualname);
        return -1;
      }
      Py_ssize_t j;
      for (j = co->co_posonlyargcount; j < total_args; j++) {
        if (PyTuple_GET_ITEM(co->co_localsplusnames, j) == keyword) goto kw_found;
      }
      for (j = co->co_posonlyargcount; j < total_args; j++) {
        int cmp = PyObject_RichCompareBool(keyword, PyTuple_GET_ITEM(co->co_localsplusnames, j), Py_EQ);
        if (cmp > 0) goto kw_found;
        if (cmp < 0) return -1;
      }
      if (kwdict == NULL) {
        if (co->co_posonlyargcount &&
            positional_only_passed_as_keyword(co, &PyTuple_GET_ITEM(kwnames, 0), kwcount, func->func_qualname)) {
          return -1;
        }
        PyErr_Format(PyExc_TypeError, "%U() got an unexpected keyword argument '%S'", func->func_qualname, keyword);
        return -1;
      }
      if (PyDict_SetItem(kwdict, keyword, value) < 0) return -1;
      continue;
    kw_found:
      if (localsplus[j] != NULL) {
        PyErr_Format(PyExc_TypeError, "%U() got multiple values for argument '%S'", func->func_qualname, keyword);
        return -1;
      }
      localsplus[j] = Py_NewRef(value);
    }
  }
  if (argcount > co->co_argcount && !(co->co_flags & CO_VARARGS)) {
    return too_many_positional(co, argcount, func->func_defaults, localsplus, func->func_qualname);
  }
  if (argcount < co->co_argcount) {
    Py_ssize_t defcount = func->func_defaults == NULL ? 0 : PyTuple_GET_SIZE(func->func_defaults);
    Py_ssize_t m = co->co_argcount - defcount;
    Py_ssize_t missing = 0;
    for (Py_ssize_t i = argcount; i < m; i++) {
      if (localsplus[i] == NULL) missing++;
    }
    if (missing) return missing_arguments(co, missing, defcount, localsplus, func->func_qualname);
    Py_ssize_t i = n > m ? n - m : 0;
    for (; i < defcount; i++) {
      if (localsplus[m + i] == NULL) localsplus[m + i] = Py_NewRef(PyTuple_GET_ITEM(func->func_defaults, i));
    }
  }
  if (co->co_kwonlyargcount > 0) {
    Py_ssize_t missing = 0;
    for (Py_ssize_t i = co->co_argcount; i < total_args; i++) {
      if (localsplus[i] != NULL) continue;
      if (func->func_kwdefaults != NULL) {
        PyObject *def;
        if (PyDict_GetItemRef(func->func_kwdefaults, PyTuple_GET_ITEM(co->co_localsplusnames, i), &def) < 0) return -1;
        if (def) {
          localsplus[i] = def;
          continue;
        }
      }
      missing++;
    }
    if (missing) return missing_arguments(co, missing, -1, localsplus, func->func_qualname);
  }
  return 0;
}

static PyObject *gen_new(PycFrame *f, PycBody body, PyFunctionObject *func);

PyObject *pyc_call(PyObject *callable, PyObject *const *args, size_t nargsf, PyObject *kwnames, PycBody body) {
  PyFunctionObject *func = (PyFunctionObject *)callable;
  PyCodeObject *co = (PyCodeObject *)func->func_code;
  PyObject *locals = NULL;
  if (!(co->co_flags & CO_OPTIMIZED)) {   /* a class body: the namespace pyc_build_class prepared */
    locals = pending_locals;
    pending_locals = NULL;
  }
  PycFrame *f = frame_new(co, callable, func->func_globals, func->func_builtins, locals);
  Py_XDECREF(locals);
  if (!f) return NULL;
  if (bind(f, func, co, args, (Py_ssize_t)PyVectorcall_NARGS(nargsf), kwnames) < 0) {
    f->sp = f->slots + f->nlocalsplus;
    frame_free(f);
    return NULL;
  }
  if (co->co_flags & (CO_GENERATOR | CO_COROUTINE | CO_ASYNC_GENERATOR)) return gen_new(f, body, func);
  if (Py_EnterRecursiveCall("")) {
    frame_free(f);
    return NULL;
  }
  enter(f);
  PyObject *res = body(f);
  pyc_frame_finish(f);
  leave(f);
  Py_LeaveRecursiveCall();
  frame_free(f);
  return res;
}

int pyc_make_function(PycFrame *f, vectorcallfunc entry) {
  PyObject *code = POP();
  PyObject *func = PyFunction_New(code, f->globals);
  Py_DECREF(code);
  if (!func) return -1;
  PyFunction_SetVectorcall((PyFunctionObject *)func, entry);
  PUSH(func);
  return 0;
}

int pyc_op_set_function_attribute(PycFrame *f, int oparg) {
  PyObject *func = POP();
  PyObject *attr = POP();
  int r = 0;
  switch (oparg) {
    case 1: r = PyFunction_SetDefaults(func, attr); break;
    case 2: r = PyFunction_SetKwDefaults(func, attr); break;
    case 4:   /* a dict, or 3.13's tuple of (name, value) pairs, which the function turns into a dict when read */
      Py_XSETREF(((PyFunctionObject *)func)->func_annotations, Py_NewRef(attr));
      break;
    case 8: r = PyFunction_SetClosure(func, attr); break;
    default: PyErr_SetString(PyExc_SystemError, "unknown function attribute"); r = -1;
  }
  Py_DECREF(attr);
  PUSH(func);
  return r;
}

int pyc_exec_module(PyObject *globals, const char *blob, long len, PycBody body) {
  PyObject *code = PyMarshal_ReadObjectFromString(blob, len);
  if (!code) return -1;
  if (!PyCode_Check(code)) {
    Py_DECREF(code);
    PyErr_SetString(PyExc_SystemError, "compiled module data is no code object");
    return -1;
  }
  if (!PyDict_GetItemString(globals, "__builtins__") && PyDict_SetItemString(globals, "__builtins__", PyEval_GetBuiltins()) < 0) {
    Py_DECREF(code);
    return -1;
  }
  /* (the frame's function: CPython runs a module's code as a function of it too, which is its frame's f_funcobj) */
  PyObject *func = PyFunction_New(code, globals);
  PycFrame *f = func ? frame_new((PyCodeObject *)code, func, globals, builtins_of(globals), globals) : NULL;
  Py_DECREF(code);
  Py_XDECREF(func);
  if (!f) return -1;
  enter(f);
  PyObject *res = body(f);
  pyc_frame_finish(f);
  leave(f);
  frame_free(f);
  if (!res) return -1;
  Py_DECREF(res);
  return 0;
}

/* ---- generators and coroutines: the body runs on a stack of its own (ucontext) ---- */

#define PYC_GEN_STACK (16u << 20)   /* reserved, not committed (MAP_NORESERVE): pages are taken as they are touched */

typedef struct PycGen {
  PyObject_HEAD
  PycFrame *frame;
  PycBody body;
  PyObject *name, *qualname, *code;
  PyObject *weakreflist;
  PyObject *exc_state;      /* the exception the generator is handling while suspended (sys.exception() in it) */
  ucontext_t ctx, caller;
  void *stack;
  int state;                /* 0 created, 1 suspended, 2 running, 3 finished */
  int throwing;             /* the value passed in is an exception to raise at the yield */
  PyObject *transfer;       /* in: the sent value or exception; out: the yielded value, or the result (NULL: error) */
  /* async generators (genobject.c's ag_*) */
  PyObject *ag_finalizer;   /* sys.set_asyncgen_hooks' finalizer when it was first iterated */
  int ag_hooks_inited, ag_running_async, ag_closed;
} PycGen;

static PyTypeObject PycGen_Type, PycCoro_Type, PycAsyncGen_Type;

static void gen_entry(unsigned lo, unsigned hi) {
  PycGen *g = (PycGen *)(((uintptr_t)hi << 32) | (uintptr_t)lo);
  PyObject *res = g->body(g->frame);
  pyc_frame_finish(g->frame);   /* (still linked: a frame object of it gets its f_back) */
  g->transfer = res;
  g->state = 3;
  setcontext(&g->caller);
}

static PyObject *gen_new(PycFrame *f, PycBody body, PyFunctionObject *func) {
  PyCodeObject *co = f->code;
  PyTypeObject *tp = (co->co_flags & CO_COROUTINE)        ? &PycCoro_Type
                     : (co->co_flags & CO_ASYNC_GENERATOR) ? &PycAsyncGen_Type
                                                           : &PycGen_Type;
  PycGen *g = PyObject_GC_New(PycGen, tp);
  if (!g) {
    frame_free(f);
    return NULL;
  }
  g->frame = f;
  g->body = body;
  g->name = Py_NewRef(func->func_name);
  g->qualname = Py_NewRef(func->func_qualname);
  g->code = Py_NewRef(co);
  g->weakreflist = NULL;
  g->exc_state = NULL;
  g->stack = NULL;
  g->state = 0;
  g->throwing = 0;
  g->transfer = NULL;
  g->ag_finalizer = NULL;
  g->ag_hooks_inited = g->ag_running_async = g->ag_closed = 0;
  f->gen = g;
  PyObject_GC_Track(g);
  return (PyObject *)g;
}

static void gen_release(PycGen *g) {
  if (g->frame) {
    frame_free(g->frame);
    g->frame = NULL;
  }
  if (g->stack) {
    munmap(g->stack, PYC_GEN_STACK);
    g->stack = NULL;
  }
}

/* Runs the generator up to its next yield or its end. VALUE is a new reference to the value sent in (or the exception
 * to raise, when THROWING). Returns 1 with *out the yielded value, 0 with *out the result (finished), or -1 (error). */
static int gen_resume(PycGen *g, PyObject *value, int throwing, PyObject **out) {
  *out = NULL;
  if (g->state == 2) {
    Py_DECREF(value);
    PyErr_SetString(PyExc_ValueError, Py_IS_TYPE(g, &PycGen_Type) ? "generator already executing"
                                                                   : "coroutine already executing");
    return -1;
  }
  if (g->state == 3) {
    if (throwing) {
      PyErr_SetRaisedException(value);
      return -1;
    }
    Py_DECREF(value);
    if (Py_IS_TYPE(g, &PycCoro_Type)) {
      PyErr_SetString(PyExc_RuntimeError, "cannot reuse already awaited coroutine");
      return -1;
    }
    *out = Py_NewRef(Py_None);
    return 0;
  }
  if (g->state == 0 && throwing) {   /* thrown into before it started: it ends with the exception, nothing runs */
    g->state = 3;
    gen_release(g);
    PyErr_SetRaisedException(value);
    return -1;
  }
  if (g->state == 0) {
    if (!throwing && value != Py_None) {
      Py_DECREF(value);
      PyErr_SetString(PyExc_TypeError, Py_IS_TYPE(g, &PycGen_Type)
                                           ? "can't send non-None value to a just-started generator"
                                           : "can't send non-None value to a just-started coroutine");
      return -1;
    }
    g->stack = mmap(NULL, PYC_GEN_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g->stack == MAP_FAILED) {
      g->stack = NULL;
      Py_DECREF(value);
      PyErr_NoMemory();
      return -1;
    }
    getcontext(&g->ctx);
    g->ctx.uc_stack.ss_sp = g->stack;
    g->ctx.uc_stack.ss_size = PYC_GEN_STACK;
    g->ctx.uc_link = NULL;
    uintptr_t p = (uintptr_t)g;
    makecontext(&g->ctx, (void (*)(void))gen_entry, 2, (unsigned)(p & 0xffffffffu), (unsigned)(p >> 32));
  }
  g->transfer = value;
  g->throwing = throwing;
  g->state = 2;
  /* The generator's handled exception is its own while it runs. */
  PyObject *caller_exc = PyErr_GetHandledException();
  PyErr_SetHandledException(g->exc_state);
  Py_CLEAR(g->exc_state);
  Py_INCREF(g);
  enter(g->frame);
  swapcontext(&g->caller, &g->ctx);
  leave(g->frame);
  g->exc_state = PyErr_GetHandledException();
  PyErr_SetHandledException(caller_exc);
  Py_XDECREF(caller_exc);
  PyObject *res = g->transfer;
  g->transfer = NULL;
  int finished = g->state == 3;
  if (!finished) g->state = 1;
  Py_DECREF(g);
  if (finished) {
    gen_release(g);
    Py_CLEAR(g->exc_state);
    if (!res) {
      /* A StopIteration out of a generator becomes RuntimeError (PEP 479): the body's handler does it. */
      return -1;
    }
    *out = res;
    return 0;
  }
  *out = res;
  return 1;
}

int pyc_op_yield_value(PycFrame *f, int oparg) {
  (void)oparg;
  PycGen *g = f->gen;
  PyObject *v = POP();
  g->transfer = v;
  g->state = 1;
  swapcontext(&g->ctx, &g->caller);
  PyObject *in = g->transfer;
  g->transfer = NULL;
  if (g->throwing) {
    g->throwing = 0;
    PyErr_SetRaisedException(in);
    return -1;
  }
  PUSH(in);
  return 0;
}

/* next() and send(): the StopIteration of a finished generator carries its result. */
static PyObject *gen_send_ex(PycGen *g, PyObject *arg, int exc) {
  PyObject *out;
  int r = gen_resume(g, Py_NewRef(arg), exc, &out);
  if (r == 1) return out;
  if (r == 0) {
    _PyGen_SetStopIterationValue(out);
    Py_DECREF(out);
    return NULL;
  }
  return NULL;
}

static PySendResult gen_am_send(PyObject *self, PyObject *arg, PyObject **result) {
  PyObject *out;
  int r = gen_resume((PycGen *)self, Py_NewRef(arg), 0, &out);
  *result = out;
  if (r == 1) return PYGEN_NEXT;
  if (r == 0) return PYGEN_RETURN;
  return PYGEN_ERROR;
}

static PyObject *gen_iternext(PyObject *self) {
  PyObject *out;
  int r = gen_resume((PycGen *)self, Py_NewRef(Py_None), 0, &out);
  if (r == 1) return out;
  if (r == 0) {
    if (out != Py_None) _PyGen_SetStopIterationValue(out);
    Py_DECREF(out);
  }
  return NULL;
}

static PyObject *gen_send(PyObject *self, PyObject *arg) { return gen_send_ex((PycGen *)self, arg, 0); }

/* The exception of throw(value) / throw(type[, value[, tb]]) (a new reference), or NULL. */
static PyObject *throw_exception(PyObject *const *args, Py_ssize_t nargs) {
  if (nargs < 1 || nargs > 3) {
    PyErr_SetString(PyExc_TypeError, "throw expected at least 1 argument");
    return NULL;
  }
  PyObject *typ = args[0], *val = nargs > 1 ? args[1] : NULL, *tb = nargs > 2 ? args[2] : NULL;
  PyObject *exc;
  if (PyExceptionClass_Check(typ)) {
    if (val && PyExceptionInstance_Check(val)) {
      exc = Py_NewRef(val);
    } else {
      exc = val && val != Py_None ? PyObject_CallOneArg(typ, val) : PyObject_CallNoArgs(typ);
      if (!exc) return NULL;
    }
  } else if (PyExceptionInstance_Check(typ)) {
    if (val && val != Py_None) {
      PyErr_SetString(PyExc_TypeError, "instance exception may not have a separate value");
      return NULL;
    }
    exc = Py_NewRef(typ);
  } else {
    PyErr_Format(PyExc_TypeError, "exceptions must be classes or instances deriving from BaseException, not %s",
                 Py_TYPE(typ)->tp_name);
    return NULL;
  }
  if (tb && tb != Py_None) PyException_SetTraceback(exc, tb);
  return exc;
}
/* throw(...): the exception is raised at the yield. */
static PyObject *gen_throw(PyObject *self, PyObject *const *args, Py_ssize_t nargs) {
  PyObject *exc = throw_exception(args, nargs);
  return exc ? gen_send_ex((PycGen *)self, exc, 1) : NULL;
}

static PyObject *gen_close(PyObject *self, PyObject *unused) {
  (void)unused;
  PycGen *g = (PycGen *)self;
  if (g->state == 0 || g->state == 3) {
    g->state = 3;
    gen_release(g);
    Py_RETURN_NONE;
  }
  PyObject *exc = PyObject_CallNoArgs(PyExc_GeneratorExit);
  if (!exc) return NULL;
  PyObject *out;
  int r = gen_resume(g, exc, 1, &out);
  if (r == 1) {
    Py_DECREF(out);
    PyErr_SetString(PyExc_RuntimeError, Py_IS_TYPE(g, &PycGen_Type)       ? "generator ignored GeneratorExit"
                                         : Py_IS_TYPE(g, &PycAsyncGen_Type) ? "async generator ignored GeneratorExit"
                                                                            : "coroutine ignored GeneratorExit");
    return NULL;
  }
  if (r == 0) return out;
  if (PyErr_ExceptionMatches(PyExc_StopIteration) || PyErr_ExceptionMatches(PyExc_GeneratorExit)) {
    PyErr_Clear();
    Py_RETURN_NONE;
  }
  return NULL;
}

/* A suspended generator that goes away is closed: its finally blocks run (PEP 442's tp_finalize, as genobject.c's
 * _PyGen_Finalize). An async generator goes to the finalizer of sys.set_asyncgen_hooks when it has one (asyncio's
 * schedules aclose()). */
static void gen_finalize(PyObject *self) {
  PycGen *g = (PycGen *)self;
  if (g->state != 1) return;
  PyObject *exc = PyErr_GetRaisedException();
  PyObject *r;
  if (Py_IS_TYPE(g, &PycAsyncGen_Type) && g->ag_finalizer && !g->ag_closed) {
    r = PyObject_CallOneArg(g->ag_finalizer, self);
  } else {
    r = gen_close(self, NULL);
  }
  if (!r) PyErr_WriteUnraisable(self);
  Py_XDECREF(r);
  PyErr_SetRaisedException(exc);
}

static void gen_dealloc(PyObject *self) {
  PycGen *g = (PycGen *)self;
  if (PyObject_CallFinalizerFromDealloc(self) < 0) return;   /* resurrected */
  PyObject_GC_UnTrack(g);
  if (g->weakreflist) PyObject_ClearWeakRefs(self);
  gen_release(g);
  Py_XDECREF(g->name);
  Py_XDECREF(g->qualname);
  Py_XDECREF(g->code);
  Py_XDECREF(g->exc_state);
  Py_XDECREF(g->ag_finalizer);
  PyObject_GC_Del(g);
}

static int gen_traverse(PyObject *self, visitproc visit, void *arg) {
  PycGen *g = (PycGen *)self;
  Py_VISIT(g->code);
  Py_VISIT(g->exc_state);
  Py_VISIT(g->ag_finalizer);
  if (g->frame && g->state != 2) {
    for (PyObject **p = g->frame->slots; p < g->frame->sp; ++p) Py_VISIT(*p);
    Py_VISIT(g->frame->func);
    Py_VISIT(g->frame->locals);
  }
  return 0;
}

static PyObject *gen_repr(PyObject *self) {
  PycGen *g = (PycGen *)self;
  const char *kind = Py_IS_TYPE(g, &PycGen_Type) ? "generator" : Py_IS_TYPE(g, &PycCoro_Type) ? "coroutine" : "async_generator";
  return PyUnicode_FromFormat("<%s object %S at %p>", kind, g->qualname, self);
}

static PyObject *gen_get_running(PyObject *self, void *c) {
  (void)c;
  PycGen *g = (PycGen *)self;
  return PyBool_FromLong(Py_IS_TYPE(g, &PycAsyncGen_Type) ? g->ag_running_async : g->state == 2);
}
static PyObject *gen_get_suspended(PyObject *self, void *c) {
  (void)c;
  return PyBool_FromLong(((PycGen *)self)->state == 1);
}
static PyObject *gen_get_none(PyObject *self, void *c) {
  (void)self;
  (void)c;
  Py_RETURN_NONE;
}
static PyObject *gen_get_name(PyObject *self, void *c) {
  (void)c;
  return Py_NewRef(((PycGen *)self)->name);
}
static PyObject *gen_get_qualname(PyObject *self, void *c) {
  (void)c;
  return Py_NewRef(((PycGen *)self)->qualname);
}
static PyObject *gen_get_code(PyObject *self, void *c) {
  (void)c;
  return Py_NewRef(((PycGen *)self)->code);
}
static PyObject *gen_await(PyObject *self, PyObject *unused) {
  (void)unused;
  return Py_NewRef(self);
}

static PyMethodDef gen_methods[] = {
    {"send", gen_send, METH_O, NULL},
    {"throw", (PyCFunction)(void (*)(void))gen_throw, METH_FASTCALL, NULL},
    {"close", gen_close, METH_NOARGS, NULL},
    {NULL, NULL, 0, NULL},
};
static PyMethodDef coro_methods[] = {
    {"send", gen_send, METH_O, NULL},
    {"throw", (PyCFunction)(void (*)(void))gen_throw, METH_FASTCALL, NULL},
    {"close", gen_close, METH_NOARGS, NULL},
    {"__await__", gen_await, METH_NOARGS, NULL},
    {NULL, NULL, 0, NULL},
};
static PyGetSetDef gen_getset[] = {
    {"__name__", gen_get_name, NULL, NULL, NULL},
    {"__qualname__", gen_get_qualname, NULL, NULL, NULL},
    {"gi_running", gen_get_running, NULL, NULL, NULL},
    {"gi_suspended", gen_get_suspended, NULL, NULL, NULL},
    {"gi_frame", gen_get_none, NULL, NULL, NULL},
    {"gi_yieldfrom", gen_get_none, NULL, NULL, NULL},
    {"gi_code", gen_get_code, NULL, NULL, NULL},
    {"cr_running", gen_get_running, NULL, NULL, NULL},
    {"cr_suspended", gen_get_suspended, NULL, NULL, NULL},
    {"cr_frame", gen_get_none, NULL, NULL, NULL},
    {"cr_await", gen_get_none, NULL, NULL, NULL},
    {"cr_code", gen_get_code, NULL, NULL, NULL},
    {"ag_running", gen_get_running, NULL, NULL, NULL},
    {"ag_suspended", gen_get_suspended, NULL, NULL, NULL},
    {"ag_await", gen_get_none, NULL, NULL, NULL},
    {"ag_frame", gen_get_none, NULL, NULL, NULL},
    {"ag_code", gen_get_code, NULL, NULL, NULL},
    {NULL, NULL, NULL, NULL, NULL},
};
static PyObject *coro_am_await(PyObject *self) { return Py_NewRef(self); }
static PyAsyncMethods gen_as_async = {0, 0, 0, gen_am_send};
static PyAsyncMethods coro_as_async = {coro_am_await, 0, 0, gen_am_send};

static PyTypeObject PycGen_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "generator",
    .tp_basicsize = sizeof(PycGen),
    .tp_dealloc = gen_dealloc,
    .tp_finalize = gen_finalize,
    .tp_as_async = &gen_as_async,
    .tp_repr = gen_repr,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = gen_traverse,
    .tp_weaklistoffset = offsetof(PycGen, weakreflist),
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = gen_iternext,
    .tp_methods = gen_methods,
    .tp_getset = gen_getset,
};
/* ---- async generators (genobject.c's): the body yields two kinds of value. `yield v` yields v wrapped (the
 * ASYNC_GEN_WRAP intrinsic): the value of the awaitable that asend()/anext() returned, which finishes it. Anything
 * else is an await in the body passing a value up to the event loop: the awaitable yields it. ---- */

typedef struct {
  PyObject_HEAD
  PyObject *value;
} PycAGValue;

static void agvalue_dealloc(PyObject *self) {
  PyObject_GC_UnTrack(self);
  Py_XDECREF(((PycAGValue *)self)->value);
  PyObject_GC_Del(self);
}
static int agvalue_traverse(PyObject *self, visitproc visit, void *arg) {
  Py_VISIT(((PycAGValue *)self)->value);
  return 0;
}
static PyTypeObject PycAGValue_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "async_generator_wrapped_value",
    .tp_basicsize = sizeof(PycAGValue),
    .tp_dealloc = agvalue_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = agvalue_traverse,
};

static PyObject *agen_wrap(PyObject *v) {
  PycAGValue *w = PyObject_GC_New(PycAGValue, &PycAGValue_Type);
  if (!w) return NULL;
  w->value = Py_NewRef(v);
  PyObject_GC_Track(w);
  return (PyObject *)w;
}

/* The first iteration: sys.set_asyncgen_hooks' firstiter is called, and its finalizer kept (async_gen_init_hooks). */
static int agen_init_hooks(PycGen *g) {
  if (g->ag_hooks_inited) return 0;
  g->ag_hooks_inited = 1;
  PyThreadState *t = ts();
  if (t->async_gen_finalizer) g->ag_finalizer = Py_NewRef(t->async_gen_finalizer);
  if (t->async_gen_firstiter) {
    PyObject *firstiter = Py_NewRef(t->async_gen_firstiter);
    PyObject *r = PyObject_CallOneArg(firstiter, (PyObject *)g);
    Py_DECREF(firstiter);
    if (!r) return -1;
    Py_DECREF(r);
  }
  return 0;
}

/* Runs the body to its next yield (VALUE: a new reference to the value sent in, or the exception when THROWING): the
 * yielded value, or NULL with no exception set when the body finished, or NULL with the exception. */
static PyObject *agen_step(PycGen *g, PyObject *value, int throwing) {
  PyObject *out;
  int r = gen_resume(g, value, throwing, &out);
  if (r == 1) return out;
  if (r == 0) Py_DECREF(out);   /* (an async generator returns None) */
  return NULL;
}

/* What the awaitable makes of a step (async_gen_unwrap_value): a yielded wrapped value finishes it (StopIteration with
 * the value); the end of the body is StopAsyncIteration; an await's value passes through. */
static PyObject *agen_unwrap(PycGen *g, PyObject *res) {
  if (!res) {
    if (!PyErr_Occurred()) PyErr_SetNone(PyExc_StopAsyncIteration);
    if (PyErr_ExceptionMatches(PyExc_StopAsyncIteration) || PyErr_ExceptionMatches(PyExc_GeneratorExit)) g->ag_closed = 1;
    g->ag_running_async = 0;
    return NULL;
  }
  if (Py_IS_TYPE(res, &PycAGValue_Type)) {
    _PyGen_SetStopIterationValue(((PycAGValue *)res)->value);
    Py_DECREF(res);
    g->ag_running_async = 0;
    return NULL;
  }
  return res;
}

enum { AW_INIT, AW_ITER, AW_CLOSED };

/* The awaitable of asend(v) and __anext__(). */
typedef struct {
  PyObject_HEAD
  PycGen *gen;
  PyObject *sendval;
  int state;
} PycAGASend;

static PyTypeObject PycAGASend_Type, PycAGAThrow_Type;

static PyObject *asend_send(PyObject *self, PyObject *arg) {
  PycAGASend *o = (PycAGASend *)self;
  if (o->state == AW_CLOSED) {
    PyErr_SetString(PyExc_RuntimeError, "cannot reuse already awaited __anext__()/asend()");
    return NULL;
  }
  if (o->state == AW_INIT) {
    if (o->gen->ag_running_async) {
      o->state = AW_CLOSED;
      PyErr_SetString(PyExc_RuntimeError, "anext(): asynchronous generator is already running");
      return NULL;
    }
    if (!arg || arg == Py_None) arg = o->sendval;
    o->state = AW_ITER;
  }
  o->gen->ag_running_async = 1;
  PyObject *r = agen_unwrap(o->gen, agen_step(o->gen, Py_NewRef(arg ? arg : Py_None), 0));
  if (!r) o->state = AW_CLOSED;
  return r;
}
static PyObject *asend_iternext(PyObject *self) { return asend_send(self, NULL); }
static PyObject *asend_throw(PyObject *self, PyObject *const *args, Py_ssize_t nargs) {
  PycAGASend *o = (PycAGASend *)self;
  if (o->state == AW_CLOSED) {
    PyErr_SetString(PyExc_RuntimeError, "cannot reuse already awaited __anext__()/asend()");
    return NULL;
  }
  if (o->state == AW_INIT) {
    if (o->gen->ag_running_async) {
      o->state = AW_CLOSED;
      PyErr_SetString(PyExc_RuntimeError, "anext(): asynchronous generator is already running");
      return NULL;
    }
    o->state = AW_ITER;
    o->gen->ag_running_async = 1;
  }
  PyObject *exc = throw_exception(args, nargs);
  if (!exc) return NULL;
  PyObject *r = agen_unwrap(o->gen, agen_step(o->gen, exc, 1));
  if (!r) o->state = AW_CLOSED;
  return r;
}
static PyObject *aw_close(PyObject *self, PyObject *unused);

static void asend_dealloc(PyObject *self) {
  PycAGASend *o = (PycAGASend *)self;
  PyObject_GC_UnTrack(o);
  Py_XDECREF(o->gen);
  Py_XDECREF(o->sendval);
  PyObject_GC_Del(o);
}
static int asend_traverse(PyObject *self, visitproc visit, void *arg) {
  PycAGASend *o = (PycAGASend *)self;
  Py_VISIT(o->gen);
  Py_VISIT(o->sendval);
  return 0;
}
static PyMethodDef asend_methods[] = {
    {"send", asend_send, METH_O, NULL},
    {"throw", (PyCFunction)(void (*)(void))asend_throw, METH_FASTCALL, NULL},
    {"close", aw_close, METH_NOARGS, NULL},
    {NULL, NULL, 0, NULL},
};
static PyAsyncMethods aw_as_async = {PyObject_SelfIter, 0, 0, 0};
static PyTypeObject PycAGASend_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "async_generator_asend",
    .tp_basicsize = sizeof(PycAGASend),
    .tp_dealloc = asend_dealloc,
    .tp_as_async = &aw_as_async,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = asend_traverse,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = asend_iternext,
    .tp_methods = asend_methods,
};

/* The awaitable of athrow(...) and aclose() (args NULL). */
typedef struct {
  PyObject_HEAD
  PycGen *gen;
  PyObject *args;
  int state;
} PycAGAThrow;

static PyObject *aw_close(PyObject *self, PyObject *unused) {
  (void)unused;
  /* (PycAGASend and PycAGAThrow share the layout of their head: gen, then a reference, then state) */
  if (Py_IS_TYPE(self, &PycAGASend_Type)) {
    ((PycAGASend *)self)->state = AW_CLOSED;
  } else {
    ((PycAGAThrow *)self)->state = AW_CLOSED;
  }
  Py_RETURN_NONE;
}

/* athrow/aclose's end with an exception (async_gen_athrow_send's check_error): aclose() is done when the body ends. */
static PyObject *athrow_error(PycAGAThrow *o) {
  o->gen->ag_running_async = 0;
  o->state = AW_CLOSED;
  if (!o->args && (PyErr_ExceptionMatches(PyExc_StopAsyncIteration) || PyErr_ExceptionMatches(PyExc_GeneratorExit))) {
    PyErr_Clear();
    PyErr_SetNone(PyExc_StopIteration);
  }
  return NULL;
}
/* aclose() whose body yielded a value instead of ending. */
static PyObject *athrow_ignored(PycAGAThrow *o, PyObject *res) {
  o->gen->ag_running_async = 0;
  Py_DECREF(res);
  o->state = AW_CLOSED;
  PyErr_SetString(PyExc_RuntimeError, "async generator ignored GeneratorExit");
  return NULL;
}

static PyObject *athrow_send(PyObject *self, PyObject *arg) {
  PycAGAThrow *o = (PycAGAThrow *)self;
  PycGen *g = o->gen;
  if (!arg) arg = Py_None;
  if (o->state == AW_CLOSED) {
    PyErr_SetString(PyExc_RuntimeError, "cannot reuse already awaited aclose()/athrow()");
    return NULL;
  }
  if (g->state == 3) {
    o->state = AW_CLOSED;
    PyErr_SetNone(PyExc_StopIteration);
    return NULL;
  }
  PyObject *res;
  if (o->state == AW_INIT) {
    if (g->ag_running_async) {
      o->state = AW_CLOSED;
      PyErr_SetString(PyExc_RuntimeError, o->args ? "athrow(): asynchronous generator is already running"
                                                  : "aclose(): asynchronous generator is already running");
      return NULL;
    }
    if (g->ag_closed) {
      o->state = AW_CLOSED;
      PyErr_SetNone(PyExc_StopAsyncIteration);
      return NULL;
    }
    if (arg != Py_None) {
      PyErr_SetString(PyExc_RuntimeError, "can't send non-None value to a just-started coroutine");
      return NULL;
    }
    o->state = AW_ITER;
    g->ag_running_async = 1;
    PyObject *exc;
    if (!o->args) {
      g->ag_closed = 1;
      exc = PyObject_CallNoArgs(PyExc_GeneratorExit);
    } else {
      exc = throw_exception(&PyTuple_GET_ITEM(o->args, 0), PyTuple_GET_SIZE(o->args));
    }
    if (!exc) return athrow_error(o);
    res = agen_step(g, exc, 1);
    if (!o->args) {
      if (res && Py_IS_TYPE(res, &PycAGValue_Type)) return athrow_ignored(o, res);
    } else {
      res = agen_unwrap(g, res);
    }
    return res ? res : athrow_error(o);
  }
  res = agen_step(g, Py_NewRef(arg), 0);
  if (!o->args) {
    if (!res) return athrow_error(o);
    if (Py_IS_TYPE(res, &PycAGValue_Type)) return athrow_ignored(o, res);
    return res;
  }
  res = agen_unwrap(g, res);
  return res ? res : athrow_error(o);
}
static PyObject *athrow_iternext(PyObject *self) { return athrow_send(self, NULL); }
static PyObject *athrow_throw(PyObject *self, PyObject *const *args, Py_ssize_t nargs) {
  PycAGAThrow *o = (PycAGAThrow *)self;
  if (o->state == AW_CLOSED) {
    PyErr_SetString(PyExc_RuntimeError, "cannot reuse already awaited aclose()/athrow()");
    return NULL;
  }
  PyObject *exc = throw_exception(args, nargs);
  if (!exc) return NULL;
  PyObject *res = agen_step(o->gen, exc, 1);
  if (!o->args) {
    if (res && Py_IS_TYPE(res, &PycAGValue_Type)) return athrow_ignored(o, res);
    return res ? res : athrow_error(o);
  }
  res = agen_unwrap(o->gen, res);
  return res ? res : athrow_error(o);
}
static void athrow_dealloc(PyObject *self) {
  PycAGAThrow *o = (PycAGAThrow *)self;
  PyObject_GC_UnTrack(o);
  Py_XDECREF(o->gen);
  Py_XDECREF(o->args);
  PyObject_GC_Del(o);
}
static int athrow_traverse(PyObject *self, visitproc visit, void *arg) {
  PycAGAThrow *o = (PycAGAThrow *)self;
  Py_VISIT(o->gen);
  Py_VISIT(o->args);
  return 0;
}
static PyMethodDef athrow_methods[] = {
    {"send", athrow_send, METH_O, NULL},
    {"throw", (PyCFunction)(void (*)(void))athrow_throw, METH_FASTCALL, NULL},
    {"close", aw_close, METH_NOARGS, NULL},
    {NULL, NULL, 0, NULL},
};
static PyTypeObject PycAGAThrow_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "async_generator_athrow",
    .tp_basicsize = sizeof(PycAGAThrow),
    .tp_dealloc = athrow_dealloc,
    .tp_as_async = &aw_as_async,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = athrow_traverse,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = athrow_iternext,
    .tp_methods = athrow_methods,
};

static PyObject *agen_asend_new(PycGen *g, PyObject *v) {
  if (agen_init_hooks(g) < 0) return NULL;
  PycAGASend *o = PyObject_GC_New(PycAGASend, &PycAGASend_Type);
  if (!o) return NULL;
  o->gen = (PycGen *)Py_NewRef(g);
  o->sendval = Py_NewRef(v);
  o->state = AW_INIT;
  PyObject_GC_Track(o);
  return (PyObject *)o;
}
static PyObject *agen_athrow_new(PycGen *g, PyObject *args) {
  if (agen_init_hooks(g) < 0) return NULL;
  PycAGAThrow *o = PyObject_GC_New(PycAGAThrow, &PycAGAThrow_Type);
  if (!o) return NULL;
  o->gen = (PycGen *)Py_NewRef(g);
  o->args = Py_XNewRef(args);
  o->state = AW_INIT;
  PyObject_GC_Track(o);
  return (PyObject *)o;
}

static PyObject *agen_anext(PyObject *self) { return agen_asend_new((PycGen *)self, Py_None); }
static PyObject *agen_asend(PyObject *self, PyObject *v) { return agen_asend_new((PycGen *)self, v); }
static PyObject *agen_athrow(PyObject *self, PyObject *const *args, Py_ssize_t nargs) {
  if (nargs < 1 || nargs > 3) {
    PyErr_Format(PyExc_TypeError, "athrow expected at least 1 argument, got %zd", nargs);
    return NULL;
  }
  PyObject *t = PyTuple_New(nargs);
  if (!t) return NULL;
  for (Py_ssize_t i = 0; i < nargs; i++) PyTuple_SET_ITEM(t, i, Py_NewRef(args[i]));
  PyObject *r = agen_athrow_new((PycGen *)self, t);
  Py_DECREF(t);
  return r;
}
static PyObject *agen_aclose(PyObject *self, PyObject *unused) {
  (void)unused;
  return agen_athrow_new((PycGen *)self, NULL);
}
static PyMethodDef agen_methods[] = {
    {"asend", agen_asend, METH_O, NULL},
    {"athrow", (PyCFunction)(void (*)(void))agen_athrow, METH_FASTCALL, NULL},
    {"aclose", agen_aclose, METH_NOARGS, NULL},
    {NULL, NULL, 0, NULL},
};
static PyAsyncMethods agen_as_async = {0, PyObject_SelfIter, agen_anext, 0};
static PyTypeObject PycAsyncGen_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "async_generator",
    .tp_basicsize = sizeof(PycGen),
    .tp_dealloc = gen_dealloc,
    .tp_finalize = gen_finalize,
    .tp_as_async = &agen_as_async,
    .tp_repr = gen_repr,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = gen_traverse,
    .tp_weaklistoffset = offsetof(PycGen, weakreflist),
    .tp_methods = agen_methods,
    .tp_getset = gen_getset,
};

static PyTypeObject PycCoro_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "coroutine",
    .tp_basicsize = sizeof(PycGen),
    .tp_dealloc = gen_dealloc,
    .tp_finalize = gen_finalize,
    .tp_as_async = &coro_as_async,
    .tp_repr = gen_repr,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_traverse = gen_traverse,
    .tp_weaklistoffset = offsetof(PycGen, weakreflist),
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = gen_iternext,
    .tp_methods = coro_methods,
    .tp_getset = gen_getset,
};

/* ---- the operand stack ---- */

int pyc_op_pop_top(PycFrame *f, int oparg) {
  (void)oparg;
  Py_XDECREF(POP());
  return 0;
}
int pyc_op_push_null(PycFrame *f, int oparg) {
  (void)oparg;
  PUSH(NULL);
  return 0;
}
int pyc_op_end_for(PycFrame *f, int oparg) { return pyc_op_pop_top(f, oparg); }
int pyc_op_end_send(PycFrame *f, int oparg) {   /* (receiver, value -- value) */
  (void)oparg;
  PyObject *v = POP();
  Py_DECREF(POP());
  PUSH(v);
  return 0;
}
int pyc_op_copy(PycFrame *f, int oparg) {
  PUSH(Py_XNewRef(PEEK(oparg)));
  return 0;
}
int pyc_op_swap(PycFrame *f, int oparg) {
  PyObject *t = TOP();
  TOP() = PEEK(oparg);
  PEEK(oparg) = t;
  return 0;
}
int pyc_op_return_generator(PycFrame *f, int oparg) {   /* the generator object exists already: its POP_TOP pops this */
  (void)oparg;
  PUSH(Py_NewRef(Py_None));
  return 0;
}

/* ---- constants and names ---- */

int pyc_op_load_const(PycFrame *f, int oparg) {
  PUSH(Py_NewRef(PyTuple_GET_ITEM(f->consts, oparg)));
  return 0;
}

static int unbound_local(PycFrame *f, int i) {
  _PyEval_FormatExcCheckArg(ts(), PyExc_UnboundLocalError,
                            "cannot access local variable '%s' where it is not associated with a value",
                            PyTuple_GET_ITEM(f->code->co_localsplusnames, i));
  return -1;
}
int pyc_op_load_fast(PycFrame *f, int oparg) {
  PyObject *v = LOCAL(oparg);
  if (!v) return unbound_local(f, oparg);
  PUSH(Py_NewRef(v));
  return 0;
}
int pyc_op_load_fast_check(PycFrame *f, int oparg) { return pyc_op_load_fast(f, oparg); }
int pyc_op_load_fast_and_clear(PycFrame *f, int oparg) {
  PUSH(LOCAL(oparg));
  LOCAL(oparg) = NULL;
  return 0;
}
int pyc_op_load_fast_load_fast(PycFrame *f, int oparg) {
  if (pyc_op_load_fast(f, oparg >> 4) < 0) return -1;
  return pyc_op_load_fast(f, oparg & 15);
}
int pyc_op_store_fast(PycFrame *f, int oparg) {
  PyObject *old = LOCAL(oparg);
  LOCAL(oparg) = POP();
  Py_XDECREF(old);
  return 0;
}
int pyc_op_store_fast_load_fast(PycFrame *f, int oparg) {
  pyc_op_store_fast(f, oparg >> 4);
  return pyc_op_load_fast(f, oparg & 15);
}
int pyc_op_store_fast_store_fast(PycFrame *f, int oparg) {
  pyc_op_store_fast(f, oparg >> 4);
  return pyc_op_store_fast(f, oparg & 15);
}
int pyc_op_delete_fast(PycFrame *f, int oparg) {
  PyObject *v = LOCAL(oparg);
  if (!v) return unbound_local(f, oparg);
  LOCAL(oparg) = NULL;
  Py_DECREF(v);
  return 0;
}

int pyc_op_make_cell(PycFrame *f, int oparg) {
  PyObject *cell = PyCell_New(LOCAL(oparg));
  if (!cell) return -1;
  Py_XSETREF(LOCAL(oparg), cell);
  return 0;
}
int pyc_op_copy_free_vars(PycFrame *f, int oparg) {
  PyObject *closure = ((PyFunctionObject *)f->func)->func_closure;
  int offset = f->nlocalsplus - oparg;
  for (int i = 0; i < oparg; ++i) LOCAL(offset + i) = Py_NewRef(PyTuple_GET_ITEM(closure, i));
  return 0;
}
int pyc_op_load_deref(PycFrame *f, int oparg) {
  PyObject *v = PyCell_GET(LOCAL(oparg));
  if (!v) {
    _PyEval_FormatExcUnbound(ts(), f->code, oparg);
    return -1;
  }
  PUSH(Py_NewRef(v));
  return 0;
}
int pyc_op_store_deref(PycFrame *f, int oparg) {
  PyObject *v = POP();
  PyObject *cell = LOCAL(oparg);
  PyObject *old = PyCell_GET(cell);
  PyCell_SET(cell, v);
  Py_XDECREF(old);
  return 0;
}
int pyc_op_delete_deref(PycFrame *f, int oparg) {
  PyObject *cell = LOCAL(oparg);
  PyObject *old = PyCell_GET(cell);
  if (!old) {
    _PyEval_FormatExcUnbound(ts(), f->code, oparg);
    return -1;
  }
  PyCell_SET(cell, NULL);
  Py_DECREF(old);
  return 0;
}

/* A global: the module's dict, then the builtins. */
static PyObject *load_global(PycFrame *f, PyObject *name) {
  PyObject *v;
  if (PyDict_GetItemRef(f->globals, name, &v) < 0) return NULL;
  if (v) return v;
  if (PyDict_GetItemRef(f->builtins, name, &v) < 0) return NULL;
  if (!v) _PyEval_FormatExcCheckArg(ts(), PyExc_NameError, "name '%.200s' is not defined", name);
  return v;
}
int pyc_op_load_global(PycFrame *f, int oparg) {
  PyObject *v = load_global(f, NAME(oparg >> 1));
  if (!v) return -1;
  PUSH(v);
  if (oparg & 1) PUSH(NULL);
  return 0;
}
int pyc_op_store_global(PycFrame *f, int oparg) {
  PyObject *v = POP();
  int r = PyDict_SetItem(f->globals, NAME(oparg), v);
  Py_DECREF(v);
  return r;
}
int pyc_op_delete_global(PycFrame *f, int oparg) {
  int r = PyDict_DelItem(f->globals, NAME(oparg));
  if (r < 0 && PyErr_ExceptionMatches(PyExc_KeyError)) {
    PyErr_Clear();
    _PyEval_FormatExcCheckArg(ts(), PyExc_NameError, "name '%.200s' is not defined", NAME(oparg));
  }
  return r;
}

static int mapping_get(PyObject *map, PyObject *key, PyObject **v) {
  if (PyDict_CheckExact(map)) return PyDict_GetItemRef(map, key, v);
  return PyMapping_GetOptionalItem(map, key, v);
}
int pyc_op_load_name(PycFrame *f, int oparg) {
  PyObject *name = NAME(oparg), *v;
  if (!f->locals) {
    PyErr_Format(PyExc_SystemError, "no locals when loading %R", name);
    return -1;
  }
  if (mapping_get(f->locals, name, &v) < 0) return -1;
  if (!v && !(v = load_global(f, name))) return -1;
  PUSH(v);
  return 0;
}
int pyc_op_store_name(PycFrame *f, int oparg) {
  PyObject *v = POP();
  if (!f->locals) {
    Py_DECREF(v);
    PyErr_Format(PyExc_SystemError, "no locals found when storing %R", NAME(oparg));
    return -1;
  }
  int r = PyDict_CheckExact(f->locals) ? PyDict_SetItem(f->locals, NAME(oparg), v)
                                       : PyObject_SetItem(f->locals, NAME(oparg), v);
  Py_DECREF(v);
  return r;
}
int pyc_op_delete_name(PycFrame *f, int oparg) {
  PyObject *name = NAME(oparg);
  if (!f->locals) {
    PyErr_Format(PyExc_SystemError, "no locals when deleting %R", name);
    return -1;
  }
  if (PyObject_DelItem(f->locals, name) < 0) {
    _PyEval_FormatExcCheckArg(ts(), PyExc_NameError, "name '%.200s' is not defined", name);
    return -1;
  }
  return 0;
}
int pyc_op_load_locals(PycFrame *f, int oparg) {
  (void)oparg;
  if (!f->locals) {
    PyErr_SetString(PyExc_SystemError, "no locals found");
    return -1;
  }
  PUSH(Py_NewRef(f->locals));
  return 0;
}
int pyc_op_load_from_dict_or_globals(PycFrame *f, int oparg) {   /* (mapping -- v) */
  PyObject *map = POP(), *v;
  PyObject *name = NAME(oparg);
  int r = mapping_get(map, name, &v);
  Py_DECREF(map);
  if (r < 0) return -1;
  if (!v && !(v = load_global(f, name))) return -1;
  PUSH(v);
  return 0;
}
int pyc_op_load_from_dict_or_deref(PycFrame *f, int oparg) {   /* (class_dict -- value) */
  PyObject *map = POP(), *v;
  PyObject *name = PyTuple_GET_ITEM(f->code->co_localsplusnames, oparg);
  int r = mapping_get(map, name, &v);
  Py_DECREF(map);
  if (r < 0) return -1;
  if (!v) {
    v = Py_XNewRef(PyCell_GET(LOCAL(oparg)));
    if (!v) {
      _PyEval_FormatExcUnbound(ts(), f->code, oparg);
      return -1;
    }
  }
  PUSH(v);
  return 0;
}
int pyc_op_setup_annotations(PycFrame *f, int oparg) {
  (void)oparg;
  if (!f->locals) {
    PyErr_SetString(PyExc_SystemError, "no locals found when setting up annotations");
    return -1;
  }
  PyObject *ann;
  if (mapping_get(f->locals, PYC_ID(__annotations__), &ann) < 0) return -1;
  if (ann) {
    Py_DECREF(ann);
    return 0;
  }
  ann = PyDict_New();
  if (!ann) return -1;
  int r = PyObject_SetItem(f->locals, PYC_ID(__annotations__), ann);
  Py_DECREF(ann);
  return r;
}
int pyc_op_load_assertion_error(PycFrame *f, int oparg) {
  (void)oparg;
  PUSH(Py_NewRef(PyExc_AssertionError));
  return 0;
}

/* ---- attributes ---- */

int pyc_op_load_attr(PycFrame *f, int oparg) {
  PyObject *owner = POP();
  PyObject *v = PyObject_GetAttr(owner, NAME(oparg >> 1));
  Py_DECREF(owner);
  if (!v) return -1;
  PUSH(v);
  if (oparg & 1) PUSH(NULL);   /* the method form: a bound method and no self, which CALL takes the same */
  return 0;
}
int pyc_op_store_attr(PycFrame *f, int oparg) {   /* (v, owner --) */
  PyObject *owner = POP(), *v = POP();
  int r = PyObject_SetAttr(owner, NAME(oparg), v);
  Py_DECREF(owner);
  Py_DECREF(v);
  return r;
}
int pyc_op_delete_attr(PycFrame *f, int oparg) {
  PyObject *owner = POP();
  int r = PyObject_DelAttr(owner, NAME(oparg));
  Py_DECREF(owner);
  return r;
}
/* (global_super, class, self -- attr, null if method): super(class, self).name. The zero-argument form passes the
 * __class__ cell and the first argument too, so both forms are the two-argument call here. */
int pyc_op_load_super_attr(PycFrame *f, int oparg) {
  PyObject *self = POP(), *cls = POP(), *gsuper = POP();
  PyObject *args[2] = {cls, self};
  PyObject *sup = PyObject_Vectorcall(gsuper, args, 2, NULL);
  Py_DECREF(gsuper);
  Py_DECREF(cls);
  Py_DECREF(self);
  if (!sup) return -1;
  PyObject *v = PyObject_GetAttr(sup, NAME(oparg >> 2));
  Py_DECREF(sup);
  if (!v) return -1;
  PUSH(v);
  if (oparg & 1) PUSH(NULL);
  return 0;
}

/* ---- operators ---- */

int pyc_op_binary_op(PycFrame *f, int oparg) {
  PyObject *rhs = POP(), *lhs = POP();
  PyObject *res = _PyEval_BinaryOps[oparg](lhs, rhs);
  Py_DECREF(lhs);
  Py_DECREF(rhs);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_compare_op(PycFrame *f, int oparg) {
  PyObject *rhs = POP(), *lhs = POP();
  PyObject *res = PyObject_RichCompare(lhs, rhs, oparg >> 5);
  Py_DECREF(lhs);
  Py_DECREF(rhs);
  if (!res) return -1;
  if (oparg & 16) {
    int b = PyObject_IsTrue(res);
    Py_DECREF(res);
    if (b < 0) return -1;
    res = PyBool_FromLong(b);
  }
  PUSH(res);
  return 0;
}
int pyc_op_contains_op(PycFrame *f, int oparg) {
  PyObject *rhs = POP(), *lhs = POP();
  int r = PySequence_Contains(rhs, lhs);
  Py_DECREF(lhs);
  Py_DECREF(rhs);
  if (r < 0) return -1;
  PUSH(PyBool_FromLong(r ^ oparg));
  return 0;
}
int pyc_op_is_op(PycFrame *f, int oparg) {
  PyObject *rhs = POP(), *lhs = POP();
  int r = (lhs == rhs) ^ oparg;
  Py_DECREF(lhs);
  Py_DECREF(rhs);
  PUSH(PyBool_FromLong(r));
  return 0;
}
static int unary(PycFrame *f, PyObject *(*op)(PyObject *)) {
  PyObject *v = POP();
  PyObject *res = op(v);
  Py_DECREF(v);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_unary_negative(PycFrame *f, int oparg) {
  (void)oparg;
  return unary(f, PyNumber_Negative);
}
int pyc_op_unary_invert(PycFrame *f, int oparg) {
  (void)oparg;
  return unary(f, PyNumber_Invert);
}
int pyc_op_unary_not(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = POP();
  int b = PyObject_IsTrue(v);
  Py_DECREF(v);
  if (b < 0) return -1;
  PUSH(PyBool_FromLong(!b));
  return 0;
}
int pyc_op_to_bool(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = POP();
  int b = PyObject_IsTrue(v);
  Py_DECREF(v);
  if (b < 0) return -1;
  PUSH(PyBool_FromLong(b));
  return 0;
}
static int pop_truth(PycFrame *f) {
  PyObject *v = POP();
  int b = PyObject_IsTrue(v);
  Py_DECREF(v);
  return b;
}
int pyc_pop_jump_if_true(PycFrame *f) { return pop_truth(f); }
int pyc_pop_jump_if_false(PycFrame *f) {
  int b = pop_truth(f);
  return b < 0 ? -1 : !b;
}
int pyc_pop_jump_if_none(PycFrame *f) {
  PyObject *v = POP();
  int r = v == Py_None;
  Py_DECREF(v);
  return r;
}
int pyc_pop_jump_if_not_none(PycFrame *f) {
  PyObject *v = POP();
  int r = v != Py_None;
  Py_DECREF(v);
  return r;
}

/* ---- subscripts and slices ---- */

int pyc_op_binary_subscr(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *sub = POP(), *container = POP();
  PyObject *res = PyObject_GetItem(container, sub);
  Py_DECREF(sub);
  Py_DECREF(container);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_store_subscr(PycFrame *f, int oparg) {   /* (v, container, sub --) */
  (void)oparg;
  PyObject *sub = POP(), *container = POP(), *v = POP();
  int r = PyObject_SetItem(container, sub, v);
  Py_DECREF(sub);
  Py_DECREF(container);
  Py_DECREF(v);
  return r;
}
int pyc_op_delete_subscr(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *sub = POP(), *container = POP();
  int r = PyObject_DelItem(container, sub);
  Py_DECREF(sub);
  Py_DECREF(container);
  return r;
}
int pyc_op_build_slice(PycFrame *f, int oparg) {
  PyObject *step = oparg == 3 ? POP() : NULL;
  PyObject *stop = POP(), *start = POP();
  PyObject *s = PySlice_New(start, stop, step);
  Py_DECREF(start);
  Py_DECREF(stop);
  Py_XDECREF(step);
  if (!s) return -1;
  PUSH(s);
  return 0;
}
int pyc_op_binary_slice(PycFrame *f, int oparg) {   /* (container, start, stop -- res) */
  (void)oparg;
  PyObject *stop = POP(), *start = POP(), *container = POP();
  PyObject *s = PySlice_New(start, stop, NULL);
  Py_DECREF(start);
  Py_DECREF(stop);
  PyObject *res = s ? PyObject_GetItem(container, s) : NULL;
  Py_XDECREF(s);
  Py_DECREF(container);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_store_slice(PycFrame *f, int oparg) {   /* (v, container, start, stop --) */
  (void)oparg;
  PyObject *stop = POP(), *start = POP(), *container = POP(), *v = POP();
  PyObject *s = PySlice_New(start, stop, NULL);
  Py_DECREF(start);
  Py_DECREF(stop);
  int r = s ? PyObject_SetItem(container, s, v) : -1;
  Py_XDECREF(s);
  Py_DECREF(container);
  Py_DECREF(v);
  return r;
}

/* ---- building containers and strings ---- */

int pyc_op_build_tuple(PycFrame *f, int oparg) {
  PyObject *t = PyTuple_New(oparg);
  if (!t) return -1;
  for (int i = oparg - 1; i >= 0; --i) PyTuple_SET_ITEM(t, i, POP());
  PUSH(t);
  return 0;
}
int pyc_op_build_list(PycFrame *f, int oparg) {
  PyObject *l = PyList_New(oparg);
  if (!l) return -1;
  for (int i = oparg - 1; i >= 0; --i) PyList_SET_ITEM(l, i, POP());
  PUSH(l);
  return 0;
}
int pyc_op_build_set(PycFrame *f, int oparg) {
  PyObject *s = PySet_New(NULL);
  int err = s ? 0 : -1;
  for (int i = oparg; i > 0; --i) {
    PyObject *item = PEEK(i);
    if (err == 0) err = PySet_Add(s, item);
    Py_DECREF(item);
  }
  f->sp -= oparg;
  if (err < 0) {
    Py_XDECREF(s);
    return -1;
  }
  PUSH(s);
  return 0;
}
int pyc_op_build_map(PycFrame *f, int oparg) {
  PyObject *d = _PyDict_NewPresized(oparg);
  int err = d ? 0 : -1;
  for (int i = 2 * oparg; i > 0; i -= 2) {
    PyObject *k = PEEK(i), *v = PEEK(i - 1);
    if (err == 0) err = PyDict_SetItem(d, k, v);
    Py_DECREF(k);
    Py_DECREF(v);
  }
  f->sp -= 2 * oparg;
  if (err < 0) {
    Py_XDECREF(d);
    return -1;
  }
  PUSH(d);
  return 0;
}
int pyc_op_build_const_key_map(PycFrame *f, int oparg) {   /* (values[oparg], keys -- map) */
  PyObject *keys = POP();
  PyObject *d = _PyDict_NewPresized(oparg);
  int err = d ? 0 : -1;
  for (int i = oparg; i > 0; --i) {
    PyObject *v = PEEK(i);
    if (err == 0) err = PyDict_SetItem(d, PyTuple_GET_ITEM(keys, oparg - i), v);
    Py_DECREF(v);
  }
  f->sp -= oparg;
  Py_DECREF(keys);
  if (err < 0) {
    Py_XDECREF(d);
    return -1;
  }
  PUSH(d);
  return 0;
}
int pyc_op_build_string(PycFrame *f, int oparg) {
  PyObject *empty = PyUnicode_FromString("");
  PyObject *s = empty ? _PyUnicode_JoinArray(empty, f->sp - oparg, oparg) : NULL;
  Py_XDECREF(empty);
  for (int i = 0; i < oparg; ++i) Py_DECREF(POP());
  if (!s) return -1;
  PUSH(s);
  return 0;
}
int pyc_op_list_append(PycFrame *f, int oparg) {
  PyObject *v = POP();
  int r = PyList_Append(PEEK(oparg), v);
  Py_DECREF(v);
  return r;
}
int pyc_op_set_add(PycFrame *f, int oparg) {
  PyObject *v = POP();
  int r = PySet_Add(PEEK(oparg), v);
  Py_DECREF(v);
  return r;
}
int pyc_op_map_add(PycFrame *f, int oparg) {
  PyObject *v = POP(), *k = POP();
  int r = PyDict_SetItem(PEEK(oparg), k, v);
  Py_DECREF(k);
  Py_DECREF(v);
  return r;
}
int pyc_op_list_extend(PycFrame *f, int oparg) {
  PyObject *iterable = POP();
  int r = PyList_Extend(PEEK(oparg), iterable);
  if (r < 0 && PyErr_ExceptionMatches(PyExc_TypeError) && Py_TYPE(iterable)->tp_iter == NULL &&
      !PySequence_Check(iterable)) {
    PyErr_Clear();
    PyErr_Format(PyExc_TypeError, "Value after * must be an iterable, not %.200s", Py_TYPE(iterable)->tp_name);
  }
  Py_DECREF(iterable);
  return r;
}
int pyc_op_set_update(PycFrame *f, int oparg) {
  PyObject *iterable = POP();
  int r = _PySet_Update(PEEK(oparg), iterable);
  Py_DECREF(iterable);
  return r;
}
int pyc_op_dict_update(PycFrame *f, int oparg) {
  PyObject *update = POP();
  int r = PyDict_Update(PEEK(oparg), update);
  if (r < 0 && PyErr_ExceptionMatches(PyExc_AttributeError)) {
    PyErr_Clear();
    PyErr_Format(PyExc_TypeError, "'%.200s' object is not a mapping", Py_TYPE(update)->tp_name);
  }
  Py_DECREF(update);
  return r;
}
int pyc_op_dict_merge(PycFrame *f, int oparg) {   /* (callable, unused, unused, dict, unused[oparg-1], update) */
  PyObject *update = POP();
  PyObject *dict = PEEK(oparg);
  PyObject *callable = PEEK(oparg + 3);
  int r = _PyDict_MergeEx(dict, update, 2);
  if (r < 0) _PyEval_FormatKwargsError(ts(), callable, update);
  Py_DECREF(update);
  return r < 0 ? -1 : 0;
}

int pyc_op_unpack_sequence(PycFrame *f, int oparg) {
  PyObject *seq = POP();
  PyObject **top = f->sp + oparg;
  int ok = _PyEval_UnpackIterable(ts(), seq, oparg, -1, top);
  Py_DECREF(seq);
  if (!ok) return -1;
  f->sp += oparg;
  return 0;
}
int pyc_op_unpack_ex(PycFrame *f, int oparg) {
  PyObject *seq = POP();
  int total = (oparg & 0xFF) + (oparg >> 8) + 1;
  PyObject **top = f->sp + total;
  int ok = _PyEval_UnpackIterable(ts(), seq, oparg & 0xFF, oparg >> 8, top);
  Py_DECREF(seq);
  if (!ok) return -1;
  f->sp += total;
  return 0;
}

/* ---- formatting ---- */

int pyc_op_convert_value(PycFrame *f, int oparg) {
  PyObject *v = POP();
  PyObject *res = _PyEval_ConversionFuncs[oparg](v);
  Py_DECREF(v);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_format_simple(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = TOP();
  if (PyUnicode_CheckExact(v)) return 0;
  PyObject *res = PyObject_Format(v, NULL);
  Py_DECREF(v);
  if (!res) {
    f->sp--;
    return -1;
  }
  TOP() = res;
  return 0;
}
int pyc_op_format_with_spec(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *spec = POP(), *v = POP();
  PyObject *res = PyObject_Format(v, spec);
  Py_DECREF(v);
  Py_DECREF(spec);
  if (!res) return -1;
  PUSH(res);
  return 0;
}

/* ---- iteration ---- */

int pyc_op_get_iter(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = POP();
  PyObject *it = PyObject_GetIter(v);
  Py_DECREF(v);
  if (!it) return -1;
  PUSH(it);
  return 0;
}
int pyc_op_get_len(PycFrame *f, int oparg) {
  (void)oparg;
  Py_ssize_t n = PyObject_Length(TOP());
  if (n < 0) return -1;
  PyObject *v = PyLong_FromSsize_t(n);
  if (!v) return -1;
  PUSH(v);
  return 0;
}
/* 1: the next value is pushed; 0: exhausted (the iterator is popped); -1: error. */
int pyc_for_iter(PycFrame *f) {
  PyObject *it = TOP();
  PyObject *next = (*Py_TYPE(it)->tp_iternext)(it);
  if (next) {
    PUSH(next);
    return 1;
  }
  if (PyErr_Occurred()) {
    if (!PyErr_ExceptionMatches(PyExc_StopIteration)) return -1;
    PyErr_Clear();
  }
  Py_DECREF(POP());
  return 0;
}
int pyc_op_get_yield_from_iter(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = TOP();
  if (Py_IS_TYPE(v, &PycCoro_Type) || PyCoro_CheckExact(v)) {
    if (!(f->code->co_flags & (CO_COROUTINE | CO_ITERABLE_COROUTINE))) {
      PyErr_SetString(PyExc_TypeError, "cannot 'yield from' a coroutine object in a non-coroutine generator");
      return -1;
    }
    return 0;
  }
  if (Py_IS_TYPE(v, &PycGen_Type) || PyGen_CheckExact(v)) return 0;
  PyObject *it = PyObject_GetIter(v);
  if (!it) return -1;
  Py_DECREF(v);
  TOP() = it;
  return 0;
}
/* (receiver, v -- receiver, retval): 0 when the receiver yielded, 1 when it returned (the jump), -1 on error. */
int pyc_send(PycFrame *f) {
  PyObject *v = POP();
  PyObject *receiver = TOP();
  PyObject *retval;
  PySendResult r;
  if (v == Py_None && Py_TYPE(receiver)->tp_iternext && !(Py_TYPE(receiver)->tp_as_async &&
                                                          Py_TYPE(receiver)->tp_as_async->am_send)) {
    retval = Py_TYPE(receiver)->tp_iternext(receiver);
    if (retval) {
      r = PYGEN_NEXT;
    } else if (!PyErr_Occurred() || PyErr_ExceptionMatches(PyExc_StopIteration)) {
      if (_PyGen_FetchStopIterationValue(&retval) < 0) {
        Py_DECREF(v);
        return -1;
      }
      r = PYGEN_RETURN;
    } else {
      r = PYGEN_ERROR;
    }
  } else {
    r = PyIter_Send(receiver, v, &retval);
  }
  Py_DECREF(v);
  if (r == PYGEN_ERROR) return -1;
  PUSH(retval);
  return r == PYGEN_RETURN ? 1 : 0;
}
int pyc_op_cleanup_throw(PycFrame *f, int oparg) {   /* (sub_iter, last_sent_val, exc_value -- none, value) */
  (void)oparg;
  PyObject *exc = POP(), *last = POP(), *sub = POP();
  if (PyErr_GivenExceptionMatches(exc, PyExc_StopIteration)) {
    PyObject *value = PyObject_GetAttrString(exc, "value");
    Py_DECREF(exc);
    Py_DECREF(last);
    Py_DECREF(sub);
    if (!value) return -1;
    PUSH(Py_NewRef(Py_None));
    PUSH(value);
    return 0;
  }
  Py_DECREF(last);
  Py_DECREF(sub);
  PyErr_SetRaisedException(exc);
  return -1;
}
/* A compiled coroutine, or a generator of @types.coroutine (CO_ITERABLE_COROUTINE): awaited as itself, as CPython's
 * _PyCoro_GetAwaitableIter takes its own. */
static int pyc_coro_like(PyObject *v) {
  return Py_IS_TYPE(v, &PycCoro_Type) ||
         (Py_IS_TYPE(v, &PycGen_Type) && (((PyCodeObject *)((PycGen *)v)->code)->co_flags & CO_ITERABLE_COROUTINE));
}
static PyObject *awaitable_iter(PyObject *v) { return pyc_coro_like(v) ? Py_NewRef(v) : _PyCoro_GetAwaitableIter(v); }
int pyc_op_get_awaitable(PycFrame *f, int oparg) {
  PyObject *v = POP();
  PyObject *it = awaitable_iter(v);
  if (!it) _PyEval_FormatAwaitableError(ts(), Py_TYPE(v), oparg);
  Py_DECREF(v);
  if (!it) return -1;
  PUSH(it);
  return 0;
}
int pyc_op_get_aiter(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *obj = POP();
  unaryfunc getter = Py_TYPE(obj)->tp_as_async ? Py_TYPE(obj)->tp_as_async->am_aiter : NULL;
  if (!getter) {
    PyErr_Format(PyExc_TypeError, "'async for' requires an object with __aiter__ method, got %.100s", Py_TYPE(obj)->tp_name);
    Py_DECREF(obj);
    return -1;
  }
  PyObject *iter = getter(obj);
  Py_DECREF(obj);
  if (!iter) return -1;
  if (!Py_TYPE(iter)->tp_as_async || !Py_TYPE(iter)->tp_as_async->am_anext) {
    PyErr_Format(PyExc_TypeError, "'async for' received an object from __aiter__ that does not implement __anext__: %.100s",
                 Py_TYPE(iter)->tp_name);
    Py_DECREF(iter);
    return -1;
  }
  PUSH(iter);
  return 0;
}
int pyc_op_get_anext(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *aiter = TOP();
  unaryfunc getter = Py_TYPE(aiter)->tp_as_async ? Py_TYPE(aiter)->tp_as_async->am_anext : NULL;
  if (!getter) {
    PyErr_Format(PyExc_TypeError, "'async for' requires an iterator with __anext__ method, got %.100s",
                 Py_TYPE(aiter)->tp_name);
    return -1;
  }
  PyObject *next = getter(aiter);
  if (!next) return -1;
  PyObject *awaitable = awaitable_iter(next);
  Py_DECREF(next);
  if (!awaitable) return -1;
  PUSH(awaitable);
  return 0;
}
int pyc_op_end_async_for(PycFrame *f, int oparg) {   /* (awaitable, exc --) */
  (void)oparg;
  PyObject *exc = POP(), *awaitable = POP();
  Py_DECREF(awaitable);
  if (PyErr_GivenExceptionMatches(exc, PyExc_StopAsyncIteration)) {
    Py_DECREF(exc);
    return 0;
  }
  PyErr_SetRaisedException(exc);
  return -1;
}

/* ---- calls ---- */

static int finish_call(PycFrame *f, PyObject *res, int consumed) {
  for (int i = 0; i < consumed; ++i) Py_XDECREF(POP());
  if (!res) return -1;
  PUSH(res);
  return 0;
}
/* (callable, self_or_null, args[oparg] -- res) */
int pyc_op_call(PycFrame *f, int oparg) {
  PyObject **args = f->sp - oparg;
  PyObject *self = args[-1], *callable = args[-2];
  PyObject *res = self ? PyObject_Vectorcall(callable, args - 1, (size_t)oparg + 1, NULL)
                       : PyObject_Vectorcall(callable, args, (size_t)oparg, NULL);
  return finish_call(f, res, oparg + 2);
}
/* (callable, self_or_null, args[oparg], kwnames -- res) */
int pyc_op_call_kw(PycFrame *f, int oparg) {
  PyObject *kwnames = POP();
  PyObject **args = f->sp - oparg;
  PyObject *self = args[-1], *callable = args[-2];
  Py_ssize_t npos = oparg - PyTuple_GET_SIZE(kwnames);
  PyObject *res = self ? PyObject_Vectorcall(callable, args - 1, (size_t)npos + 1, kwnames)
                       : PyObject_Vectorcall(callable, args, (size_t)npos, kwnames);
  Py_DECREF(kwnames);
  return finish_call(f, res, oparg + 2);
}
/* (func, unused, callargs, kwargs if oparg & 1 -- result) */
int pyc_op_call_function_ex(PycFrame *f, int oparg) {
  PyObject *kwargs = (oparg & 1) ? POP() : NULL;
  PyObject *callargs = POP();
  PyObject *func = PEEK(2);
  if (!PyTuple_CheckExact(callargs)) {
    if (Py_TYPE(callargs)->tp_iter == NULL && !PySequence_Check(callargs)) {
      PyObject *fs = _PyObject_FunctionStr(func);
      if (fs) {
        PyErr_Format(PyExc_TypeError, "%U argument after * must be an iterable, not %.200s", fs, Py_TYPE(callargs)->tp_name);
        Py_DECREF(fs);
      }
      Py_DECREF(callargs);
      Py_XDECREF(kwargs);
      return finish_call(f, NULL, 2);
    }
    PyObject *t = PySequence_Tuple(callargs);
    Py_DECREF(callargs);
    if (!t) {
      Py_XDECREF(kwargs);
      return finish_call(f, NULL, 2);
    }
    callargs = t;
  }
  PyObject *res = PyObject_Call(func, callargs, kwargs);
  Py_DECREF(callargs);
  Py_XDECREF(kwargs);
  return finish_call(f, res, 2);
}

static int import_star(PycFrame *f, PyObject *from);
static PyObject *stopiteration_error(PycFrame *f, PyObject *exc);

int pyc_op_call_intrinsic_1(PycFrame *f, int oparg) {
  PyObject *v = POP();
  PyObject *res;
  if (oparg == INTRINSIC_IMPORT_STAR) {
    int r = import_star(f, v);
    Py_DECREF(v);
    if (r < 0) return -1;
    res = Py_NewRef(Py_None);
  } else if (oparg == INTRINSIC_ASYNC_GEN_WRAP) {
    res = agen_wrap(v);
    Py_DECREF(v);
  } else if (oparg == INTRINSIC_STOPITERATION_ERROR) {
    res = stopiteration_error(f, v);
    Py_DECREF(v);
  } else {
    res = _PyIntrinsics_UnaryFunctions[oparg].func(ts(), v);
    Py_DECREF(v);
  }
  if (!res) return -1;
  PUSH(res);
  return 0;
}
int pyc_op_call_intrinsic_2(PycFrame *f, int oparg) {
  PyObject *v1 = POP(), *v2 = POP();
  PyObject *res = _PyIntrinsics_BinaryFunctions[oparg].func(ts(), v2, v1);
  Py_DECREF(v1);
  Py_DECREF(v2);
  if (!res) return -1;
  PUSH(res);
  return 0;
}

/* A StopIteration out of a generator's body (PEP 479), as RuntimeError; the handler of the whole body raises it. */
static PyObject *stopiteration_error(PycFrame *f, PyObject *exc) {
  int flags = f->code->co_flags;
  const char *msg = NULL;
  if (PyErr_GivenExceptionMatches(exc, PyExc_StopIteration)) {
    msg = (flags & CO_COROUTINE) ? "coroutine raised StopIteration" : "generator raised StopIteration";
  } else if ((flags & CO_ASYNC_GENERATOR) && PyErr_GivenExceptionMatches(exc, PyExc_StopAsyncIteration)) {
    msg = "async generator raised StopAsyncIteration";
  }
  if (msg) {
    PyObject *message = PyUnicode_FromString(msg);
    PyObject *err = message ? PyObject_CallOneArg(PyExc_RuntimeError, message) : NULL;
    Py_XDECREF(message);
    if (!err) return NULL;
    PyException_SetCause(err, Py_NewRef(exc));
    PyException_SetContext(err, Py_NewRef(exc));
    PyErr_SetRaisedException(err);
    return NULL;
  }
  return Py_NewRef(exc);
}

/* ---- exceptions ---- */

int pyc_op_raise_varargs(PycFrame *f, int oparg) {
  PyObject *cause = oparg == 2 ? POP() : NULL;
  PyObject *exc = oparg >= 1 ? POP() : NULL;
  if (!exc) {   /* bare raise: the exception being handled */
    PyObject *handled = PyErr_GetHandledException();
    if (!handled || handled == Py_None) {
      Py_XDECREF(handled);
      PyErr_SetString(PyExc_RuntimeError, "No active exception to reraise");
      return -1;
    }
    PyErr_SetRaisedException(handled);
    return -1;
  }
  PyObject *value;
  if (PyExceptionClass_Check(exc)) {
    value = PyObject_CallNoArgs(exc);
    if (!value) goto done;
    if (!PyExceptionInstance_Check(value)) {
      PyErr_Format(PyExc_TypeError, "calling %R should have returned an instance of BaseException, not %R", exc,
                   Py_TYPE(value));
      Py_DECREF(value);
      goto done;
    }
  } else if (PyExceptionInstance_Check(exc)) {
    value = Py_NewRef(exc);
  } else {
    PyErr_SetString(PyExc_TypeError, "exceptions must derive from BaseException");
    goto done;
  }
  if (cause) {
    PyObject *fixed;
    if (PyExceptionClass_Check(cause)) {
      fixed = PyObject_CallNoArgs(cause);
      if (!fixed) {
        Py_DECREF(value);
        goto done;
      }
      if (!PyExceptionInstance_Check(fixed)) {
        PyErr_Format(PyExc_TypeError, "calling %R should have returned an instance of BaseException, not %R", cause,
                     Py_TYPE(fixed));
        Py_DECREF(fixed);
        Py_DECREF(value);
        goto done;
      }
    } else if (PyExceptionInstance_Check(cause)) {
      fixed = Py_NewRef(cause);
    } else if (cause == Py_None) {
      fixed = NULL;
    } else {
      PyErr_SetString(PyExc_TypeError, "exception causes must derive from BaseException");
      Py_DECREF(value);
      goto done;
    }
    PyException_SetCause(value, fixed);
  }
  PyErr_SetObject((PyObject *)Py_TYPE(value), value);
  Py_DECREF(value);
done:
  Py_DECREF(exc);
  Py_XDECREF(cause);
  return -1;
}
int pyc_op_reraise(PycFrame *f, int oparg) {   /* (values[oparg], exc -- values[oparg]) */
  (void)oparg;
  PyObject *exc = POP();
  PyErr_SetRaisedException(exc);
  return -1;
}
int pyc_op_push_exc_info(PycFrame *f, int oparg) {   /* (new_exc -- prev_exc, new_exc) */
  (void)oparg;
  PyObject *exc = POP();
  PyObject *prev = PyErr_GetHandledException();
  PUSH(prev ? prev : Py_NewRef(Py_None));
  PyErr_SetHandledException(exc);
  PUSH(exc);
  return 0;
}
int pyc_op_pop_except(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *exc = POP();
  PyErr_SetHandledException(exc == Py_None ? NULL : exc);
  Py_DECREF(exc);
  return 0;
}
int pyc_op_check_exc_match(PycFrame *f, int oparg) {   /* (left, right -- left, b) */
  (void)oparg;
  PyObject *right = POP();
  if (_PyEval_CheckExceptTypeValid(ts(), right) < 0) {
    Py_DECREF(right);
    return -1;
  }
  int r = PyErr_GivenExceptionMatches(TOP(), right);
  Py_DECREF(right);
  PUSH(PyBool_FromLong(r));
  return 0;
}
/* (exc_value, match_type -- rest, match): the part of the exception (group) that an except* clause takes, as
 * ceval.c's _PyEval_ExceptionGroupMatch; a naked exception that matches is wrapped in a group of its own. */
int pyc_op_check_eg_match(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *type = POP(), *exc = POP();
  PyObject *match = NULL, *rest = NULL;
  if (_PyEval_CheckExceptStarTypeValid(ts(), type) < 0) goto done;
  if (exc == Py_None) {
    match = Py_NewRef(Py_None);
    rest = Py_NewRef(Py_None);
  } else if (PyErr_GivenExceptionMatches(exc, type)) {
    if (PyObject_TypeCheck(exc, (PyTypeObject *)PyExc_BaseExceptionGroup)) {
      match = Py_NewRef(exc);
    } else {
      match = PyObject_CallFunction(PyExc_BaseExceptionGroup, "s(O)", "", exc);
      if (!match) goto done;
      PyObject *tb = PyException_GetTraceback(exc);
      if (tb) {
        PyException_SetTraceback(match, tb);
        Py_DECREF(tb);
      }
    }
    rest = Py_NewRef(Py_None);
  } else if (PyObject_TypeCheck(exc, (PyTypeObject *)PyExc_BaseExceptionGroup)) {
    PyObject *pair = PyObject_CallMethod(exc, "split", "(O)", type);
    if (!pair) goto done;
    if (!PyTuple_CheckExact(pair) || PyTuple_GET_SIZE(pair) != 2) {
      PyErr_Format(PyExc_TypeError, "%.200s.split must return a 2-tuple, got %.200s in %R", Py_TYPE(exc)->tp_name,
                   Py_TYPE(pair)->tp_name, pair);
      Py_DECREF(pair);
      goto done;
    }
    match = Py_NewRef(PyTuple_GET_ITEM(pair, 0));
    rest = Py_NewRef(PyTuple_GET_ITEM(pair, 1));
    Py_DECREF(pair);
  } else {
    match = Py_NewRef(Py_None);
    rest = Py_NewRef(exc);
  }
done:
  Py_DECREF(type);
  Py_DECREF(exc);
  if (!match) return -1;
  if (match != Py_None) PyErr_SetHandledException(match);
  PUSH(rest);
  PUSH(match);
  return 0;
}
int pyc_op_with_except_start(PycFrame *f, int oparg) {   /* (exit_func, lasti, unused, val -- ..., res) */
  (void)oparg;
  PyObject *val = PEEK(1), *exit_func = PEEK(4);
  PyObject *tb = PyException_GetTraceback(val);
  PyObject *args[3] = {(PyObject *)Py_TYPE(val), val, tb ? tb : Py_None};
  PyObject *res = PyObject_Vectorcall(exit_func, args, 3, NULL);
  Py_XDECREF(tb);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
static int before_with(PycFrame *f, PyObject *enter_name, PyObject *exit_name, const char *missing_fmt,
                       const char *missing_exit_fmt) {
  PyObject *mgr = POP();
  PyObject *enter = _PyObject_LookupSpecial(mgr, enter_name);
  if (!enter) {
    if (!PyErr_Occurred()) PyErr_Format(PyExc_TypeError, missing_fmt, Py_TYPE(mgr)->tp_name);
    Py_DECREF(mgr);
    return -1;
  }
  PyObject *exit = _PyObject_LookupSpecial(mgr, exit_name);
  if (!exit) {
    if (!PyErr_Occurred()) PyErr_Format(PyExc_TypeError, missing_exit_fmt, Py_TYPE(mgr)->tp_name);
    Py_DECREF(enter);
    Py_DECREF(mgr);
    return -1;
  }
  Py_DECREF(mgr);
  PyObject *res = PyObject_CallNoArgs(enter);
  Py_DECREF(enter);
  if (!res) {
    Py_DECREF(exit);
    return -1;
  }
  PUSH(exit);
  PUSH(res);
  return 0;
}
int pyc_op_before_with(PycFrame *f, int oparg) {
  (void)oparg;
  return before_with(f, PYC_ID(__enter__), PYC_ID(__exit__),
                     "'%.200s' object does not support the context manager protocol",
                     "'%.200s' object does not support the context manager protocol (missed __exit__ method)");
}
int pyc_op_before_async_with(PycFrame *f, int oparg) {
  (void)oparg;
  if (before_with(f, PYC_ID(__aenter__), PYC_ID(__aexit__),
                  "'%.200s' object does not support the asynchronous context manager protocol",
                  "'%.200s' object does not support the asynchronous context manager protocol (missed __aexit__ method)") < 0) {
    return -1;
  }
  PyObject *res = POP();
  PyObject *it = awaitable_iter(res);
  if (!it) _PyEval_FormatAwaitableError(ts(), Py_TYPE(res), 1);
  Py_DECREF(res);
  if (!it) return -1;
  PUSH(it);
  return 0;
}
int pyc_op_exit_init_check(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *v = POP();
  if (v != Py_None) {
    PyErr_Format(PyExc_TypeError, "__init__() should return None, not '%.200s'", Py_TYPE(v)->tp_name);
    Py_DECREF(v);
    return -1;
  }
  Py_DECREF(v);
  return 0;
}

/* ---- pattern matching ---- */

int pyc_op_match_mapping(PycFrame *f, int oparg) {
  (void)oparg;
  PUSH(PyBool_FromLong(Py_TYPE(TOP())->tp_flags & Py_TPFLAGS_MAPPING));
  return 0;
}
int pyc_op_match_sequence(PycFrame *f, int oparg) {
  (void)oparg;
  PUSH(PyBool_FromLong(Py_TYPE(TOP())->tp_flags & Py_TPFLAGS_SEQUENCE));
  return 0;
}
int pyc_op_match_keys(PycFrame *f, int oparg) {   /* (subject, keys -- subject, keys, values_or_none) */
  (void)oparg;
  PyObject *v = _PyEval_MatchKeys(ts(), PEEK(2), TOP());
  if (!v) return -1;
  PUSH(v);
  return 0;
}
int pyc_op_match_class(PycFrame *f, int oparg) {   /* (subject, type, names -- attrs) */
  PyObject *names = POP(), *type = POP(), *subject = POP();
  PyObject *attrs = _PyEval_MatchClass(ts(), subject, type, oparg, names);
  Py_DECREF(names);
  Py_DECREF(type);
  Py_DECREF(subject);
  if (!attrs) {
    if (PyErr_Occurred()) return -1;
    attrs = Py_NewRef(Py_None);
  }
  PUSH(attrs);
  return 0;
}

/* ---- imports ---- */

int pyc_op_import_name(PycFrame *f, int oparg) {   /* (level, fromlist -- res) */
  PyObject *fromlist = POP(), *level = POP();
  PyObject *name = NAME(oparg);
  PyObject *res = NULL;
  PyObject *import_func;
  if (PyDict_GetItemRef(f->builtins, PYC_ID(__import__), &import_func) < 0) goto done;
  if (!import_func) {
    PyErr_SetString(PyExc_ImportError, "__import__ not found");
    goto done;
  }
  {
    int ilevel = PyLong_AsInt(level);
    if (ilevel == -1 && PyErr_Occurred()) {
      Py_DECREF(import_func);
      goto done;
    }
    PyObject *locals = f->locals ? f->locals : Py_None;
    PyObject *args[5] = {name, f->globals, locals, fromlist, level};
    res = PyObject_Vectorcall(import_func, args, 5, NULL);
    Py_DECREF(import_func);
  }
done:
  Py_DECREF(fromlist);
  Py_DECREF(level);
  if (!res) return -1;
  PUSH(res);
  return 0;
}
/* ceval.c's import_from: an attribute, or the submodule from sys.modules, or ImportError as CPython words it. */
int pyc_op_import_from(PycFrame *f, int oparg) {
  PyObject *v = TOP(), *name = NAME(oparg), *x;
  if (PyObject_GetOptionalAttr(v, name, &x) != 0) {
    if (!x) return -1;
    PUSH(x);
    return 0;
  }
  PyObject *pkgname = NULL, *fullmodname = NULL, *pkgpath = NULL;
  if (PyObject_GetOptionalAttr(v, PYC_ID(__name__), &pkgname) < 0) return -1;
  if (pkgname && PyUnicode_Check(pkgname)) {
    fullmodname = PyUnicode_FromFormat("%U.%U", pkgname, name);
    if (!fullmodname) {
      Py_DECREF(pkgname);
      return -1;
    }
    x = PyImport_GetModule(fullmodname);
    Py_DECREF(fullmodname);
    if (x) {
      Py_DECREF(pkgname);
      PUSH(x);
      return 0;
    }
    if (PyErr_Occurred()) {
      Py_DECREF(pkgname);
      return -1;
    }
  }
  if (!pkgname || !PyUnicode_Check(pkgname)) {
    Py_XSETREF(pkgname, PyUnicode_FromString("<unknown module name>"));
    if (!pkgname) return -1;
  }
  if (PyObject_GetOptionalAttr(v, PYC_ID(__file__), &pkgpath) < 0) {
    Py_DECREF(pkgname);
    return -1;
  }
  PyObject *msg;
  if (pkgpath && PyUnicode_Check(pkgpath)) {
    msg = PyUnicode_FromFormat("cannot import name %R from %R (%S)", name, pkgname, pkgpath);
  } else {
    msg = PyUnicode_FromFormat("cannot import name %R from %R (unknown location)", name, pkgname);
  }
  if (msg) {
    PyErr_SetImportError(msg, pkgname, pkgpath);
    Py_DECREF(msg);
  }
  Py_DECREF(pkgname);
  Py_XDECREF(pkgpath);
  return -1;
}
/* from M import *: M's __all__, or its names that do not start with an underscore, into the frame's namespace. */
static int import_star(PycFrame *f, PyObject *from) {
  if (!f->locals) {
    PyErr_SetString(PyExc_SystemError, "no locals found during 'import *'");
    return -1;
  }
  PyObject *all;
  int skip_leading_underscores = 0;
  if (PyObject_GetOptionalAttr(from, PYC_ID(__all__), &all) < 0) return -1;
  if (!all) {
    PyObject *dict;
    if (PyObject_GetOptionalAttr(from, PYC_ID(__dict__), &dict) < 0) return -1;
    if (!dict) {
      PyErr_SetString(PyExc_ImportError, "from-import-* object has no __dict__ and no __all__");
      return -1;
    }
    all = PyMapping_Keys(dict);
    Py_DECREF(dict);
    if (!all) return -1;
    skip_leading_underscores = 1;
  }
  for (Py_ssize_t pos = 0;; pos++) {
    PyObject *name = PySequence_GetItem(all, pos);
    if (!name) {
      if (PyErr_ExceptionMatches(PyExc_IndexError)) {
        PyErr_Clear();
        break;
      }
      Py_DECREF(all);
      return -1;
    }
    if (!PyUnicode_Check(name)) {
      PyObject *modname = PyObject_GetAttr(from, PYC_ID(__name__));
      if (modname && PyUnicode_Check(modname)) {
        PyErr_Format(PyExc_TypeError, "%s in %U.%s must be str, not %.100s", skip_leading_underscores ? "Key" : "Item",
                     modname, skip_leading_underscores ? "__dict__" : "__all__", Py_TYPE(name)->tp_name);
      }
      Py_XDECREF(modname);
      Py_DECREF(name);
      Py_DECREF(all);
      return -1;
    }
    if (skip_leading_underscores && PyUnicode_READ_CHAR(name, 0) == '_') {
      Py_DECREF(name);
      continue;
    }
    PyObject *value = PyObject_GetAttr(from, name);
    int err = value ? (PyDict_CheckExact(f->locals) ? PyDict_SetItem(f->locals, name, value)
                                                     : PyObject_SetItem(f->locals, name, value))
                    : -1;
    Py_XDECREF(value);
    Py_DECREF(name);
    if (err < 0) {
      Py_DECREF(all);
      return -1;
    }
  }
  Py_DECREF(all);
  return 0;
}

/* ---- classes: builtins.__build_class__, which runs a compiled class body with the namespace as its locals ---- */

static PyObject *orig_build_class;

static PyObject *calculate_metaclass(PyTypeObject *metatype, PyObject *bases) {
  PyTypeObject *winner = metatype;
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bases); i++) {
    PyTypeObject *t = Py_TYPE(PyTuple_GET_ITEM(bases, i));
    if (PyType_IsSubtype(winner, t)) continue;
    if (PyType_IsSubtype(t, winner)) {
      winner = t;
      continue;
    }
    PyErr_SetString(PyExc_TypeError,
                    "metaclass conflict: the metaclass of a derived class must be a (non-strict) subclass of the "
                    "metaclasses of all its bases");
    return NULL;
  }
  return (PyObject *)winner;
}

/* bltinmodule.c's update_bases: __mro_entries__ of the bases that are not classes. */
static PyObject *update_bases(PyObject *bases) {
  Py_ssize_t n = PyTuple_GET_SIZE(bases);
  PyObject *list = NULL;
  for (Py_ssize_t i = 0; i < n; i++) {
    PyObject *base = PyTuple_GET_ITEM(bases, i);
    if (PyType_Check(base)) {
      if (list && PyList_Append(list, base) < 0) goto error;
      continue;
    }
    PyObject *meth;
    if (PyObject_GetOptionalAttr(base, PYC_ID(__mro_entries__), &meth) < 0) goto error;
    if (!meth) {
      if (list && PyList_Append(list, base) < 0) goto error;
      continue;
    }
    PyObject *new_base = PyObject_CallOneArg(meth, bases);
    Py_DECREF(meth);
    if (!new_base) goto error;
    if (!PyTuple_Check(new_base)) {
      PyErr_SetString(PyExc_TypeError, "__mro_entries__ must return a tuple");
      Py_DECREF(new_base);
      goto error;
    }
    if (!list) {
      list = PyList_New(0);
      if (!list) {
        Py_DECREF(new_base);
        goto error;
      }
      for (Py_ssize_t j = 0; j < i; j++) {
        if (PyList_Append(list, PyTuple_GET_ITEM(bases, j)) < 0) {
          Py_DECREF(new_base);
          goto error;
        }
      }
    }
    Py_ssize_t end = PyList_GET_SIZE(list);
    if (PyList_SetSlice(list, end, end, new_base) < 0) {
      Py_DECREF(new_base);
      goto error;
    }
    Py_DECREF(new_base);
  }
  if (!list) return Py_NewRef(bases);
  PyObject *res = PyList_AsTuple(list);
  Py_DECREF(list);
  return res;
error:
  Py_XDECREF(list);
  return NULL;
}

static vectorcallfunc default_function_vectorcall;

static PyObject *build_class(PyObject *self, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames) {
  (void)self;
  if (nargs < 2) {
    PyErr_SetString(PyExc_TypeError, "__build_class__: not enough arguments");
    return NULL;
  }
  PyObject *func = args[0];
  if (!PyFunction_Check(func)) {
    PyErr_SetString(PyExc_TypeError, "__build_class__: func must be a function");
    return NULL;
  }
  if (((PyFunctionObject *)func)->vectorcall == default_function_vectorcall) {
    /* a class body of interpreted code (exec, eval): CPython's own */
    return PyObject_Vectorcall(orig_build_class, args, (size_t)nargs, kwnames);
  }
  PyObject *name = args[1];
  if (!PyUnicode_Check(name)) {
    PyErr_SetString(PyExc_TypeError, "__build_class__: name is not a string");
    return NULL;
  }
  PyObject *orig_bases = PyTuple_New(nargs - 2);
  if (!orig_bases) return NULL;
  for (Py_ssize_t i = 2; i < nargs; i++) PyTuple_SET_ITEM(orig_bases, i - 2, Py_NewRef(args[i]));
  PyObject *bases = update_bases(orig_bases);
  PyObject *mkw = NULL, *meta = NULL, *ns = NULL, *cell = NULL, *cls = NULL;
  if (!bases) goto done;
  int isclass = 0;
  if (kwnames) {
    mkw = PyDict_New();
    if (!mkw) goto done;
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(kwnames); i++) {
      if (PyDict_SetItem(mkw, PyTuple_GET_ITEM(kwnames, i), args[nargs + i]) < 0) goto done;
    }
    if (PyDict_Pop(mkw, PYC_ID(metaclass), &meta) < 0) goto done;
    if (meta) isclass = PyType_Check(meta);
  }
  if (!meta) {
    meta = PyTuple_GET_SIZE(bases) == 0 ? (PyObject *)&PyType_Type : (PyObject *)Py_TYPE(PyTuple_GET_ITEM(bases, 0));
    Py_INCREF(meta);
    isclass = 1;
  }
  if (isclass) {
    PyObject *winner = calculate_metaclass((PyTypeObject *)meta, bases);
    if (!winner) goto done;
    Py_SETREF(meta, Py_NewRef(winner));
  }
  {
    PyObject *prep;
    if (PyObject_GetOptionalAttr(meta, PYC_ID(__prepare__), &prep) < 0) goto done;
    if (!prep) {
      ns = PyDict_New();
    } else {
      PyObject *pargs[2] = {name, bases};
      ns = PyObject_VectorcallDict(prep, pargs, 2, mkw);
      Py_DECREF(prep);
    }
  }
  if (!ns) goto done;
  if (!PyMapping_Check(ns)) {
    PyErr_Format(PyExc_TypeError, "%.200s.__prepare__() must return a mapping, not %.200s",
                 isclass ? ((PyTypeObject *)meta)->tp_name : "<metaclass>", Py_TYPE(ns)->tp_name);
    goto done;
  }
  /* The body: a compiled function of no parameters, whose frame takes ns as its locals. */
  Py_XSETREF(pending_locals, Py_NewRef(ns));
  cell = PyObject_CallNoArgs(func);
  Py_CLEAR(pending_locals);
  if (!cell) goto done;
  if (bases != orig_bases && PyMapping_SetItemString(ns, "__orig_bases__", orig_bases) < 0) goto done;
  {
    PyObject *margs[3] = {name, bases, ns};
    cls = PyObject_VectorcallDict(meta, margs, 3, mkw);
  }
  if (cls && PyType_Check(cls) && PyCell_Check(cell)) {
    PyObject *cell_cls = PyCell_GET(cell);
    if (cell_cls != cls) {
      if (cell_cls == NULL) {
        PyErr_Format(PyExc_RuntimeError, "__class__ not set defining %.200R as %.200R. Was __classcell__ propagated to type.__new__?",
                     name, cls);
      } else {
        PyErr_Format(PyExc_TypeError, "__class__ set to %.200R defining %.200R as %.200R", cell_cls, name, cls);
      }
      Py_CLEAR(cls);
    }
  }
done:
  Py_XDECREF(cell);
  Py_XDECREF(ns);
  Py_XDECREF(meta);
  Py_XDECREF(mkw);
  Py_XDECREF(bases);
  Py_DECREF(orig_bases);
  return cls;
}

static PyMethodDef build_class_def = {"__build_class__", (PyCFunction)(void (*)(void))build_class,
                                      METH_FASTCALL | METH_KEYWORDS, NULL};

int pyc_op_load_build_class(PycFrame *f, int oparg) {
  (void)oparg;
  PyObject *bc;
  if (PyDict_GetItemRef(f->builtins, PYC_ID(__build_class__), &bc) < 0) return -1;
  if (!bc) {
    PyErr_SetString(PyExc_NameError, "__build_class__ not found");
    return -1;
  }
  PUSH(bc);
  return 0;
}

/* ---- start-up ---- */

int pyc_runtime_init(void) {
  if (PyType_Ready(&PycGen_Type) < 0 || PyType_Ready(&PycCoro_Type) < 0 || PyType_Ready(&PycAsyncGen_Type) < 0 ||
      PyType_Ready(&PycAGValue_Type) < 0 || PyType_Ready(&PycAGASend_Type) < 0 || PyType_Ready(&PycAGAThrow_Type) < 0)
    return -1;
  /* the vectorcall a function object gets from CPython: interpreted code, which pyc_build_class leaves to CPython */
  PyObject *probe = PyRun_String("lambda: None", Py_eval_input, PyEval_GetBuiltins(), NULL);
  if (!probe) return -1;
  default_function_vectorcall = ((PyFunctionObject *)probe)->vectorcall;
  Py_DECREF(probe);
  PyObject *builtins = PyEval_GetBuiltins();
  orig_build_class = PyDict_GetItemString(builtins, "__build_class__");
  if (!orig_build_class) return -1;
  Py_INCREF(orig_build_class);
  PyObject *bc = PyCFunction_New(&build_class_def, NULL);
  if (!bc) return -1;
  int r = PyDict_SetItemString(builtins, "__build_class__", bc);
  Py_DECREF(bc);
  if (r < 0) return -1;
  return 0;
}
