- Borrow checker: library contracts, seventh batch (`tests/pathb-borrow/library7/`, docs "Library contracts, seventh batch"). The `<math.h>`
  scalar functions (`sqrt`, `sin`, `pow`, `fmod`, `round`, `ldexp`, `lround`, ... in `double` and `float`), `operator<<(const void *)` and
  `operator<<(std::string_view)` (the view's characters are read at the call, so a dead or stale view is reported), the `<iomanip>` manipulators with
  an argument and the `ios_base` manipulators (`std::hex`, `std::fixed`, ... named directly in the call), the `(const char *, n)`, `(n, c)` and
  `(string, pos, n)` overloads of `std::string`'s `insert`/`replace`/`assign` and `find(const char *, pos, n)`, `std::char_traits<char>::copy`/`move`/`find`,
  `std::__throw_out_of_range_fmt`, `std::less<T *>`, `std::system_category()`/`generic_category()` with `std::error_code`'s `==`, and
  `std::map`/`std::unordered_map::insert_or_assign`.
