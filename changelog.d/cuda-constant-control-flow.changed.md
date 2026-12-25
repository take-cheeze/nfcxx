- CUDA: more structs and local arrays of a kernel stay in registers: those behind an `operator[]` that is a `switch`, in an
  unrolled loop with a `continue`, zeroed with a `bool` field, or read by a lambda. Elements of `const` tables at a constant
  index are constants. InstantGS's playroom scene trains in 2.0 s (nvcc: 1.6 s).
