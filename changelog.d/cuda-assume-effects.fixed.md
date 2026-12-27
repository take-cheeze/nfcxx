- CUDA: the argument of `__builtin_assume` is not evaluated when it may have side effects (a call, an assignment, `++`), as in clang. Since
  the assume became a check, such an argument ran.
