- OpenMP on Path B: `atomic` on a bit-field, on `x = x + a + b`, on operands with calls and on `++` or `--` of a `_Bool` is no longer refused;
  `allocate` also gives the memory of variable-length arrays and array sections, and without an allocator uses the program's default one;
  in C, `omp section` right before an `if`, a `switch` or a `do` loop starts a section.
