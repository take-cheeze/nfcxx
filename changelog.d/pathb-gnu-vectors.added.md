- Path B: GNU vector types and x86 intrinsics (`<immintrin.h>`, Highway). A vector is a memory object, and each
  operation calls a small helper compiled by the host's GNU C++ with the enclosing function's `target` attributes,
  linked into the object. Intrinsics whose immediate is only known at run time become a switch. Files using vectors no
  longer fall back to the gcc backend, which also mixed exception runtimes (dn2cpp's StringCore and DateTimeOps).
  `docs/notes/pathb-vectors.md`, `tests/cases/vector_ops.cpp`, `tests/cases/qbe_vector_intrinsics.cpp`.
