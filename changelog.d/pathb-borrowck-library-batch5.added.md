- The Path B borrow checker has contracts for a fifth batch of library calls (`docs/notes/pathb-borrowck.md`, "Library contracts, fifth
  batch"): a `std::vector<T>` (default allocator) built from an `initializer_list` or from a pointer range over one local object, for
  elements that hold no local address (scalars, `std::string`, plain structs without user-written copy or move members, vectors of those;
  a pointer, `std::string_view` or `std::reference_wrapper` element, a stateful allocator, a range of unknown extent stays refused),
  `std::exception_ptr`'s count operations, and `push_back` of a vector of scalars into a vector of vectors. A struct whose copy or move
  constructor does more than copy members is no longer plain for `push_back` either. Checker side: the `crange`, `ilist` and `rend`
  template modes in the effects-template code.
