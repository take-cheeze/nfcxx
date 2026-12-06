- EDG (`3rd/edg`, branch `nfcxx/reflection-fixes`): a `constexpr` local's string literal read in a lambda of the same
  inline function no longer gets the lambda's own literal's name, which made the gcc backend's C define two objects of
  one name (`tests/cases/string_literal_folded_into_lambda.cpp`); `<meta>` works with libc++ (macOS): `std::__1`'s
  `string_view`, `vector` and the other library classes the intrinsics name are accepted and `meta.stdh` has no member named `__unused`.
