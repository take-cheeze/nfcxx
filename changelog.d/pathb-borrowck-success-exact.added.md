- Path B borrow checker: success conditions, `(success zero)` and `(success arg K)`, as SAL's `_Success_`. A call's
  init effects hold only where a test of its result says it succeeded, through `&&` and `||` chains too. `stat`, `lstat`,
  `fstat` and `fread` use them, so a buffer read after `fread(...) == n` is checked and one read without the test is
  `uninitialized` (`docs/notes/pathb-borrowck.md`, "Success conditions").
- Exact loaded sources, `(loaded K OFF exact)`, as `-fbounds-safety`'s `__single`: a pointer copied, not moved,
  keeps its provenance at the caller, so it may point to a single object. Inference makes loaded sources exact when
  the body verifies.
- `tools/pathb-ptx-emit/embed.cpp` writes its messages through `c_str()`: `data()`'s exclusive loan conflicted with
  the `size()` read in the same call.
