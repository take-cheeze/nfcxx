- The Ruby borrow checker lets references to provably different elements of one container be live together. A contract's
  owned source may say which element a call selects, `(owned K KIND (index N))` (the element the value argument N names) or
  `(owned K KIND (elem N))`, and `operator[]` and `at` of `std::vector`, `std::deque` and `std::string` and their `front()`
  have it. `v[0]` and `v[1]` (constants that differ), and `v[i]` and `v[i + 1]` (one local variable's value, different
  constants), no longer report `loan-conflict`, for a local vector and for one reached through a reference. The same index
  twice, two indices that are not provably different, and any call that may move, resize or destroy the elements, hand out the
  whole range, or take an iterator still conflict with every live element reference (`docs/notes/pathb-borrowck.md`,
  "Disjoint element references").
