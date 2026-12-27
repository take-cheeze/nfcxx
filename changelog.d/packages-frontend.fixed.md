- C++ front end: `(!v).member()` and `(v && w).member()` in a constant expression of a template, where the class has the operator
  (xsimd), an internal error on a lambda with captured references that is tried as a constant expression (protobuf), and `T(s)` of an
  aggregate `T` in C++20 with an explicit `operator T` of `s` (abseil's btree).
- A class object of 1, 2, 4 or 8 bytes in a register operand of an `asm` is passed as its bytes (Highway): it was refused, and a class
  with a conversion function was converted.
