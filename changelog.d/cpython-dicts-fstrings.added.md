- CPython frontend (`tools/cpython`): dicts, list and dict comprehensions, f-strings with the full format-spec language
  (`format()`, `str.format`, `str % args`), `in`, `is`, `del x[k]`, str and list methods, and `sorted`, `reversed`,
  `any`, `all`, `dict`, `format` are lowered (`tests/cpython/runtime/pyobj.c`); CI runs `tests/cpython/lower/run.sh`
  (`.github/workflows/cpython.yml`).
