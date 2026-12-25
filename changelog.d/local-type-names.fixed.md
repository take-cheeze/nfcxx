- Path B: different types with the same name in one file (classes local to two functions or to two instances of a template, tags of two
  blocks in C) were passed and returned by value with the shape of the last one, and two of the same shape gave the type after them a
  wrong one. Programs lost parts of such values without a message.
- Path B: `isfinite`, `isinf` and `isnormal` of an infinity raised the floating-point exception FE_INVALID.
