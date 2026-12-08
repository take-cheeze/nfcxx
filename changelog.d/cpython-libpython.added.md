- CPython frontend (`tools/cpython`): `tools/cpython/pycc` compiles a Python 3.13 program, and every Python module it
  imports (the standard library's and numpy's included), to one executable linked with libpython, whose objects, C API
  and extension modules it uses: `import numpy` runs the real numpy. Every opcode is lowered (classes, closures,
  generators, coroutines, exceptions, `with`, `match`, `*args`/`**kwargs`), with the runtime in
  `tests/cpython/runtime/pyc.c`; CI runs `tests/cpython/lower/run.sh` (`.github/workflows/cpython.yml`).
