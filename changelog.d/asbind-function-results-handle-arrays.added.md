- nfcasbind (`lib/asbind`): `std::function` results and data members, and arrays of handles. A `std::function` result is
  a funcdef handle (the script function it holds, or a delegate of a hidden `nfcasbind_native` object that calls a native
  callable), a `std::function` data member a pair of property accessors, and `std::vector<T *>` of a reference type
  `array<T@>` as a parameter, a non-`const` reference and a result; callbacks convert vector and string arguments
  (`tests/angelscript/handles.cpp`).
