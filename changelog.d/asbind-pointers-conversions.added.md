- nfcasbind (`lib/asbind`): a `T *` parameter to a value type (a primitive, an enum, `string`, a bound value class) is
  `T &inout` (with `asEP_ALLOW_UNSAFE_REFERENCES`; left out without it) and a `const T *` one `const T &in`; the string,
  vector, callback and pointer conversions on free operators (and their reversed forms), constructors and factories; postfix
  `++`/`--` declared in a virtual base; a reference type's own copy assignment as `opAssign`; an enum of a type wider than
  `int` refused (one registration failure and a message) instead of truncated (`tests/angelscript/pointers.cpp`).
