/* A compiled frame is an interpreter frame too: CPython's frame header (_PyInterpreterFrame) sits just before the
 * frame's slots, which are its localsplus, and the frame is linked into the thread's current_frame while it runs. So
 * everything in CPython that reads the running frames works on compiled code as on interpreted code: sys._getframe and
 * frame objects (f_back, f_lineno, f_locals), globals(), locals(), vars(), dir(), eval() and exec() of the caller,
 * super() with no arguments, the warnings module's stacklevel (and the C warnings of extension modules), typing's
 * module of a TypeVar, and tracebacks (PyTraceBack_Here). Compiled code keeps the header's instr_ptr up to date (it
 * stores the instruction's address before each instruction that can call out: tools/cpython/cpy_lower.cpp).
 *
 * The header's fields are CPython's internals (Include/internal/pycore_frame.h, 3.13), so this file is built with
 * Py_BUILD_CORE. It uses their layout and inline functions only: libpython does not export the internal functions. Its
 * one piece of frame.c is take_ownership: a frame object that outlives its frame gets the frame's state. */
#define Py_BUILD_CORE 1
#include "pyc.h"

#include <frameobject.h>
#include <stddef.h>
#include <string.h>

#include "internal/pycore_frame.h"

_Static_assert(offsetof(_PyInterpreterFrame, localsplus) == PYC_IFRAME_WORDS * sizeof(void *),
               "PYC_IFRAME_WORDS is the size of CPython's frame header");
_Static_assert(offsetof(PycFrame, slots) == offsetof(PycFrame, ihdr) + PYC_IFRAME_WORDS * sizeof(void *),
               "the slots follow the frame header (they are its localsplus)");
_Static_assert(offsetof(PycFrame, code_base) == PYC_OFF_CODE_BASE, "cpy_lower's PYC_OFF_CODE_BASE");
_Static_assert(offsetof(PycFrame, ihdr) + offsetof(_PyInterpreterFrame, instr_ptr) == PYC_OFF_INSTR_PTR,
               "cpy_lower's PYC_OFF_INSTR_PTR");

static _PyInterpreterFrame *hdr(PycFrame *f) { return (_PyInterpreterFrame *)f->ihdr; }

/* The header of a new frame (its code, function, globals, builtins and locals set), as _PyFrame_Initialize. The frame
 * holds the references; the header borrows them. */
void pyc_frame_init(PycFrame *f) {
  _PyInterpreterFrame *h = hdr(f);
  PyCodeObject *co = f->code;
  f->code_base = (char *)_PyCode_CODE(co);
  h->f_executable = (PyObject *)co;
  h->previous = NULL;
  h->f_funcobj = f->func;
  h->f_globals = f->globals;
  h->f_builtins = f->builtins;
  h->f_locals = f->locals;
  h->frame_obj = NULL;
  /* past the RESUME, as if the prologue (MAKE_CELL, COPY_FREE_VARS) ran: the frame is complete from the start */
  h->instr_ptr = _PyCode_CODE(co) + co->_co_firsttraceable + 1;
  h->stacktop = (int)co->co_nlocalsplus;
  h->return_offset = 0;
  h->owner = FRAME_OWNED_BY_THREAD;
}

/* The frame runs: it is the thread's newest frame. */
void pyc_frame_link(PycFrame *f) {
  PyThreadState *ts = PyThreadState_Get();
  hdr(f)->previous = ts->current_frame;
  ts->current_frame = hdr(f);
}
/* It returned, or yielded: the frame below is the newest again. */
void pyc_frame_unlink(PycFrame *f) {
  PyThreadState *ts = PyThreadState_Get();
  ts->current_frame = hdr(f)->previous;
  hdr(f)->previous = NULL;
}

/* The frame ends. A frame object of it that someone still holds takes its state, as frame.c's take_ownership: the
 * header (with new references to what it borrowed) and the slots' references (moved: the frame's stack is left empty),
 * with f_back the frame below while the frame is still linked. */
void pyc_frame_finish(PycFrame *f) {
  _PyInterpreterFrame *h = hdr(f);
  PyFrameObject *fo = h->frame_obj;
  if (!fo) return;
  h->frame_obj = NULL;
  if (Py_REFCNT(fo) > 1) {
    PyObject *exc = PyErr_GetRaisedException();
    if (!fo->f_back) {
      fo->f_back = PyFrame_GetBack(fo);
      PyErr_Clear();
    }
    int top = (int)(f->sp - f->slots);
    h->stacktop = top;
    _PyInterpreterFrame *own = (_PyInterpreterFrame *)fo->_f_frame_data;
    memcpy(own, h, offsetof(_PyInterpreterFrame, localsplus) + (size_t)top * sizeof(PyObject *));
    Py_INCREF(own->f_executable);
    Py_XINCREF(own->f_funcobj);
    Py_XINCREF(own->f_locals);
    own->previous = NULL;
    own->frame_obj = NULL;
    own->owner = FRAME_OWNED_BY_FRAME_OBJECT;
    fo->f_frame = own;
    f->sp = f->slots;
    h->stacktop = (int)f->code->co_nlocalsplus;
    if (!PyObject_GC_IsTracked((PyObject *)fo)) PyObject_GC_Track(fo);
    PyErr_SetRaisedException(exc);
  }
  Py_DECREF(fo);
}

/* The traceback entry of the instruction at byte offset OFF, which raised the exception that is set: the frame's
 * object (CPython makes it, as for an interpreted frame), the offset and its line. The frame is the newest. */
void pyc_frame_traceback(PycFrame *f, int off) {
  _PyInterpreterFrame *h = hdr(f);
  h->instr_ptr = (_Py_CODEUNIT *)(f->code_base + off);
  PyFrameObject *fo = h->frame_obj;
  if (!fo) {
    PyObject *exc = PyErr_GetRaisedException();
    fo = PyEval_GetFrame();
    PyErr_Clear();
    PyErr_SetRaisedException(exc);
    if (!fo || fo->f_frame != h) return;
  }
  if (PyTraceBack_Here(fo) < 0) {
    /* (the entry could not be made: the exception goes on with the traceback it had) */
  }
}
