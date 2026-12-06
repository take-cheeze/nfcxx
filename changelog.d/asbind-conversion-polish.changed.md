- nfcasbind (`lib/asbind`): a function, method, operator, constructor or factory whose argument does not convert (a
  `std::array` of the wrong length, a dictionary value of another type) is no longer called: the wrappers convert every
  argument first, and on a script exception return a value-initialized result (a factory `null`, a constructor constructs
  nothing) without writing back `&inout` arrays or dictionaries; an object a generic call returns with a script exception set
  is destroyed, as after a native call. Callbacks (`std::function` funcdefs) now take and return `std::array`, `std::span`
  parameters, maps and `std::optional<T *>` (written back through a non-`const` reference), and a `T *` parameter to a value
  type is the script function's `T &inout` (`const T &in` for `const T *`) (`tests/angelscript/conversions.cpp`).
