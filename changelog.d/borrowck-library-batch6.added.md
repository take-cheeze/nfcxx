- Borrow checker: library contracts, sixth batch (`tests/pathb-borrow/library6/`, docs "Library contracts, sixth batch"). `std::move`,
  `std::forward` and `std::addressof` of any type (including types the checker has no layout for, and instances with internal-linkage
  mangling), `erase(iterator)` of `std::map`/`set`/`unordered_map`/`unordered_set`, `std::string::insert`/`erase` by iterator,
  `std::string_view` comparisons and searches, `std::count`/`max_element`/`min_element`/`remove`/`unique`/`iota`/`lower_bound`/
  `upper_bound`/`binary_search` over scalar vector or string ranges (the two ends must come from one object: new `sbyval` template mode and
  tied-range check), `std::unique_ptr` with an empty deleter moved into vectors and maps, `std::istringstream(std::string &&)` and
  `vector::shrink_to_fit`. Fixes a hole on main: `std::unique_ptr<int> p(&local)` (a scalar pointee) was not covered by the pointer-constructor
  contract and was accepted.
