- macOS, the gcc backend: `__attribute__((vector_size(N)))` is known. EDG's macOS configuration left GNU vector types off, so
  the front end warned of an unknown attribute and took the type as its element; `scripts/setup-edg.sh` turns them on.
  `tests/cases/vector_values.cpp` passes there. A vector's `?:` still fails in EDG's C generator (`tests/cases/vector_ops.cpp`).
