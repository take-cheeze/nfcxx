/* The program: starts libpython, installs the importer of the compiled modules (pyc_modules, the build's table), runs
 * __main__'s compiled code, and prints its global `result` with print() when it has one (the tests compare that line with
 * python3's). An uncaught exception is printed as CPython prints it, and the exit status is 1 (SystemExit's own code for
 * SystemExit). Everything runs on a thread with a large stack: compiled calls nest on the C stack. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "pyc.h"

static int status;
static int prog_argc;
static char **prog_argv;

static int run(void) {
  PyObject *main_mod = PyImport_AddModule("__main__");   /* borrowed */
  if (!main_mod) return -1;
  PyObject *globals = PyModule_GetDict(main_mod);
  PyObject *file = PyUnicode_FromString(pyc_modules[0].origin);
  if (!file || PyDict_SetItemString(globals, "__file__", file) < 0) {
    Py_XDECREF(file);
    return -1;
  }
  Py_DECREF(file);
  if (pyc_modules[0].exec(globals) < 0) return -1;
  PyObject *result = PyDict_GetItemString(globals, "result");
  if (result) {
    PyObject *print = PyDict_GetItemString(PyEval_GetBuiltins(), "print");
    PyObject *r = print ? PyObject_CallOneArg(print, result) : NULL;
    if (!r) return -1;
    Py_DECREF(r);
  }
  return 0;
}

static void *program(void *arg) {
  (void)arg;
  PyConfig config;
  PyConfig_InitPythonConfig(&config);   /* the environment as python3 reads it (locale, PYTHON* variables) */
  config.site_import = 0;
  config.parse_argv = 0;                /* the program's arguments are its own, not the interpreter's options */
#ifdef PYC_HOME
  /* the Python installation the program was built against: its standard library and extension modules */
  PyStatus hs = PyConfig_SetBytesString(&config, &config.home, PYC_HOME);
  if (PyStatus_Exception(hs)) Py_ExitStatusException(hs);
#endif
  config.install_signal_handlers = 1;
  PyStatus st = PyConfig_SetBytesArgv(&config, prog_argc, prog_argv);
  if (!PyStatus_Exception(st)) st = Py_InitializeFromConfig(&config);
  PyConfig_Clear(&config);
  if (PyStatus_Exception(st)) {
    Py_ExitStatusException(st);
  }
  if (pyc_runtime_init() < 0 || pyc_install_importer(pyc_modules, pyc_nmodules) < 0 || run() < 0) {
    status = 1;
    PyErr_Print();   /* SystemExit exits here with its code */
  }
  if (Py_FinalizeEx() < 0 && status == 0) status = 120;
  return NULL;
}

int main(int argc, char **argv) {
  prog_argc = argc;
  prog_argv = argv;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, (size_t)512 << 20);
  pthread_t t;
  if (pthread_create(&t, &attr, program, NULL) != 0) {
    program(NULL);
  } else {
    pthread_join(t, NULL);
  }
  return status;
}
