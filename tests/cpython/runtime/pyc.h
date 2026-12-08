/* The runtime of the CPython frontend: the frame of compiled code (see pyc.c). */
#ifndef NFCXX_CPYTHON_PYC_H
#define NFCXX_CPYTHON_PYC_H

#define PY_SSIZE_T_CLEAN
#include <Python.h>

typedef struct PycFrame PycFrame;
typedef PyObject *(*PycBody)(PycFrame *);

/* The size of CPython's frame header (_PyInterpreterFrame up to its localsplus), in pointers, and the offsets of the
 * two fields that compiled code stores to (tools/cpython/cpy_lower.cpp has the same numbers; pyc_frame.c checks them). */
#define PYC_IFRAME_WORDS 9
#define PYC_OFF_CODE_BASE 8
#define PYC_OFF_INSTR_PTR 144

struct PycFrame {
  PyObject **sp;            /* the top of the operand stack (one past the last entry) */
  char *code_base;          /* the code's bytecode: the header's instr_ptr is an address in it */
  PyCodeObject *code;
  PyObject *func;           /* the function (a module's code: a function of it, for the frame's f_funcobj) */
  PyObject *globals, *builtins;
  PyObject *locals;         /* the namespace of a module's or class body's code (NULL in a function) */
  PyObject *consts, *names; /* the code's co_consts and co_names */
  struct PycGen *gen;       /* the generator or coroutine that runs this frame */
  int nlocalsplus;
  void *ihdr[PYC_IFRAME_WORDS]; /* CPython's frame header (pyc_frame.c): the frame is an interpreter frame too */
  PyObject *slots[];        /* co_localsplus (fast locals, cells, free variables), then the operand stack: the
                               header's localsplus */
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
/* The interpreter-frame side of a compiled frame (pyc_frame.c). */
void pyc_frame_init(PycFrame *f);
void pyc_frame_link(PycFrame *f);
void pyc_frame_unlink(PycFrame *f);
void pyc_frame_finish(PycFrame *f);
void pyc_frame_traceback(PycFrame *f, int off);

#endif /* NFCXX_CPYTHON_PYC_H */
