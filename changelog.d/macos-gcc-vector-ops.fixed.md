- macOS, the gcc backend: a GNU vector's `?:`, `!`, `&&` and `||` compile. EDG's C generator rewrote them only when gcc
  compiles its output and failed an assertion with clang; the EDG pin has the change. `tests/cases/vector_ops.cpp` passes there.
