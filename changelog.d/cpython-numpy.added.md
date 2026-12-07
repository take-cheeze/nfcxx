- CPython frontend (`tools/cpython`): `import numpy` is lowered, with a numpy subset in C (`tests/cpython/runtime/pynp.c`:
  bool/int64/float64 arrays, broadcasting, views and indexing, ufuncs, reductions with numpy's summation order, `linalg`,
  and numpy's printed text and error messages), along with floats, strs, tuples, lists, slices, attributes, method calls,
  keyword arguments to the runtime's callables, all binary operators and the common builtins; `tests/cpython/lower/np_*.py`.
