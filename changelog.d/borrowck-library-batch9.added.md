- Borrow checker: library contracts, ninth batch (`tests/pathb-borrow/library9/`, docs "Library contracts, ninth batch"). `std::minmax` of builtin values (with the
  `std::pair<const T &, const T &>` constructor it builds; several `into` effects for one pointer are now a union, and one shared source may be named twice) and
  `vector<std::pair<A, B>>::emplace_back(a, b)` of scalars, string literals and pointers. Fixes a false acceptance: `vector<T>::emplace_back` contracts copied their argument
  whatever `T` was, so `vector<std::string_view>::emplace_back(local_string)` and `vector<std::reference_wrapper<int>>::emplace_back(local)` were accepted; the element must now keep no
  local address. `std::array`, `std::optional`, by-value `std::string_view` and `__copy_m` stay refused (reasons in the docs).
  The reference-pair constructor contract is structural on the mangled name (no false error for `pair<const int &, const int *>`) and `vector::emplace_back` refuses pair elements with reference members.
