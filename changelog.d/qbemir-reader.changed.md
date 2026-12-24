- qbemir (`tools/qbe-mir`, the in-process JIT) reads QBE IL with a reader of its own (`il.h`, `il-parse.c`) and builds without
  the `3rd/qbe` submodule. It takes the same IL, in 40-70% of the time, and a phi of any number of arguments
  (QBE's parser stops at 63). Errors are `UNIT: line N: ...`.
