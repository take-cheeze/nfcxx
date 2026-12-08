/* The importer of compiled modules: a finder and loader on sys.meta_path, ahead of CPython's own, that serves the modules
 * of the program's table (pyc_modules) by running their compiled code. Any other module goes to CPython's finders: the
 * built-in and extension modules (numpy's _multiarray_umath, for instance) are CPython's to load. A Python module that is
 * not compiled in (one that the program imports only as it runs, which pycc's tracer did not see: a standard-library
 * module that a function imports, say) is CPython's too, and runs on the interpreter; with PYC_STRICT=1 in the
 * environment it is not found instead (ModuleNotFoundError), so that no module of the program runs on the interpreter
 * (the tests run so: tests/cpython/lower/run.sh). */
#include "pyc.h"

#include <stdlib.h>
#include <string.h>

static int strict(void) {
  const char *e = getenv("PYC_STRICT");
  return e && *e && strcmp(e, "0") != 0;
}

typedef struct {
  PyObject_HEAD
  const PycModule *modules;
  Py_ssize_t n;
} PycFinder;

static const PycModule *lookup(PycFinder *self, PyObject *name) {
  const char *s = PyUnicode_AsUTF8(name);
  if (!s) return NULL;
  for (Py_ssize_t i = 0; i < self->n; i++) {
    if (strcmp(self->modules[i].name, s) == 0) return &self->modules[i];
  }
  return NULL;
}

/* A module that is not compiled in: None (CPython's finders go on), unless PYC_STRICT is set and CPython would load it
 * from Python source or bytecode, which is refused then. */
static PyObject *refuse_source(PyObject *name, PyObject *path) {
  if (!strict()) Py_RETURN_NONE;
  PyObject *machinery = PyImport_ImportModule("_frozen_importlib_external");   /* loaded at start-up */
  if (!machinery) return NULL;
  PyObject *finder = PyObject_GetAttrString(machinery, "PathFinder");
  PyObject *spec = finder ? PyObject_CallMethod(finder, "find_spec", "OO", name, path) : NULL;
  Py_XDECREF(finder);
  if (!spec || spec == Py_None) {
    Py_DECREF(machinery);
    return spec;
  }
  PyObject *loader = PyObject_GetAttrString(spec, "loader");
  PyObject *src = PyObject_GetAttrString(machinery, "SourceFileLoader");
  PyObject *pyc = PyObject_GetAttrString(machinery, "SourcelessFileLoader");
  Py_DECREF(machinery);
  int interpreted = loader && src && pyc && (PyObject_IsInstance(loader, src) > 0 || PyObject_IsInstance(loader, pyc) > 0);
  Py_XDECREF(loader);
  Py_XDECREF(src);
  Py_XDECREF(pyc);
  if (PyErr_Occurred()) {
    Py_DECREF(spec);
    return NULL;
  }
  Py_DECREF(spec);
  if (interpreted) {
    PyObject *msg = PyUnicode_FromFormat("No module named '%U' (a Python module that was not compiled into the program)", name);
    if (msg) {
      PyErr_SetImportErrorSubclass(PyExc_ModuleNotFoundError, msg, name, NULL);
      Py_DECREF(msg);
    }
    return NULL;
  }
  Py_RETURN_NONE;
}

/* find_spec(name, path, target=None): a ModuleSpec whose loader is this finder, for a module of the table. */
static PyObject *finder_find_spec(PyObject *op, PyObject *const *args, Py_ssize_t nargs) {
  PycFinder *self = (PycFinder *)op;
  if (nargs < 1 || !PyUnicode_Check(args[0])) {
    PyErr_SetString(PyExc_TypeError, "find_spec() needs a module name");
    return NULL;
  }
  const PycModule *m = lookup(self, args[0]);
  if (!m) {
    if (PyErr_Occurred()) return NULL;
    return refuse_source(args[0], nargs > 1 ? args[1] : Py_None);
  }
  PyObject *machinery = PyImport_ImportModule("_frozen_importlib");   /* loaded at start-up */
  if (!machinery) return NULL;
  PyObject *spec_from_file = PyObject_GetAttrString(machinery, "ModuleSpec");
  Py_DECREF(machinery);
  if (!spec_from_file) return NULL;
  PyObject *kw = Py_BuildValue("{s:s,s:O}", "origin", m->origin, "is_package", m->is_package ? Py_True : Py_False);
  PyObject *pargs = kw ? PyTuple_Pack(2, args[0], op) : NULL;
  PyObject *spec = pargs ? PyObject_Call(spec_from_file, pargs, kw) : NULL;
  Py_XDECREF(pargs);
  Py_XDECREF(kw);
  Py_DECREF(spec_from_file);
  if (!spec) return NULL;
  if (PyObject_SetAttrString(spec, "has_location", Py_True) < 0) {
    Py_DECREF(spec);
    return NULL;
  }
  if (m->is_package) {
    /* the package's directory: where CPython's finders look for its extension submodules */
    const char *slash = strrchr(m->origin, '/');
    PyObject *dir = slash ? PyUnicode_FromStringAndSize(m->origin, slash - m->origin) : PyUnicode_FromString(".");
    PyObject *locs = dir ? PyList_New(1) : NULL;
    if (!locs) {
      Py_XDECREF(dir);
      Py_DECREF(spec);
      return NULL;
    }
    PyList_SET_ITEM(locs, 0, dir);
    int r = PyObject_SetAttrString(spec, "submodule_search_locations", locs);
    Py_DECREF(locs);
    if (r < 0) {
      Py_DECREF(spec);
      return NULL;
    }
  }
  return spec;
}

static PyObject *finder_create_module(PyObject *op, PyObject *spec) {
  (void)op;
  (void)spec;
  Py_RETURN_NONE;   /* the default module object */
}

static PyObject *finder_exec_module(PyObject *op, PyObject *module) {
  PycFinder *self = (PycFinder *)op;
  PyObject *name = PyObject_GetAttrString(module, "__name__");
  if (!name) return NULL;
  const PycModule *m = lookup(self, name);
  Py_DECREF(name);
  if (!m) {
    if (!PyErr_Occurred()) PyErr_SetString(PyExc_ImportError, "no compiled code for the module");
    return NULL;
  }
  PyObject *dict = PyModule_GetDict(module);
  if (m->exec(dict) < 0) return NULL;
  Py_RETURN_NONE;
}

static PyMethodDef finder_methods[] = {
    {"find_spec", (PyCFunction)(void (*)(void))finder_find_spec, METH_FASTCALL, NULL},
    {"create_module", finder_create_module, METH_O, NULL},
    {"exec_module", finder_exec_module, METH_O, NULL},
    {NULL, NULL, 0, NULL},
};

static PyTypeObject PycFinder_Type = {
    PyVarObject_HEAD_INIT(NULL, 0).tp_name = "pyc.CompiledFinder",
    .tp_basicsize = sizeof(PycFinder),
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_methods = finder_methods,
};

int pyc_install_importer(const PycModule *modules, Py_ssize_t n) {
  if (PyType_Ready(&PycFinder_Type) < 0) return -1;
  PycFinder *finder = PyObject_New(PycFinder, &PycFinder_Type);
  if (!finder) return -1;
  finder->modules = modules;
  finder->n = n;
  PyObject *meta_path = PySys_GetObject("meta_path");
  int r = meta_path ? PyList_Insert(meta_path, 0, (PyObject *)finder) : -1;
  Py_DECREF(finder);
  return r;
}
