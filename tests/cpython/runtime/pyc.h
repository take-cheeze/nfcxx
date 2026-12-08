/* The runtime of the CPython frontend: the frame of compiled code (see pyc.c). */
#ifndef NFCXX_CPYTHON_PYC_H
#define NFCXX_CPYTHON_PYC_H

#define PY_SSIZE_T_CLEAN
#include <Python.h>

typedef struct PycFrame PycFrame;
typedef PyObject *(*PycBody)(PycFrame *);

struct PycFrame {
  PyObject **sp;            /* the top of the operand stack (one past the last entry) */
  PyCodeObject *code;
  PyObject *func;           /* the function (NULL for a module's code) */
  PyObject *globals, *builtins;
  PyObject *locals;         /* the namespace of a module's or class body's code (NULL in a function) */
  PyObject *consts, *names; /* the code's co_consts and co_names */
  struct PycGen *gen;       /* the generator or coroutine that runs this frame */
  PycFrame *back;           /* the compiled frame that was running when this one started (or was resumed) */
  void *iframe;             /* the interpreter's frame on top when this one started: unchanged while it calls nothing
                               interpreted, which is how globals() and friends tell a compiled caller (pyc_builtins) */
  PyObject *frameobj;       /* a frame object of the code, made for traceback entries (pyc_traceback) */
  int nlocalsplus;
  PyObject *slots[];        /* co_localsplus (fast locals, cells, free variables), then the operand stack */
};

/* The entry points of compiled code (tools/cpython/cpy_lower.cpp emits the calls). */
PyObject *pyc_call(PyObject *func, PyObject *const *args, size_t nargsf, PyObject *kwnames, PycBody body);
int pyc_exec_module(PyObject *globals, const char *blob, long len, PycBody body);

/* The importer (pyc_import.c): the table of compiled modules, and the hook into sys.meta_path. */
typedef struct {
  const char *name;                 /* the module's full name */
  int (*exec)(PyObject *globals);   /* pymod_SYM: runs the module's code in its dict */
  int is_package;
  const char *origin;               /* the source file it was compiled from (__file__) */
} PycModule;
/* The program's modules (the build writes the table): pyc_modules[0] is __main__. */
extern const PycModule pyc_modules[];
extern const Py_ssize_t pyc_nmodules;
int pyc_install_importer(const PycModule *modules, Py_ssize_t n);
int pyc_runtime_init(void);

#endif /* NFCXX_CPYTHON_PYC_H */
