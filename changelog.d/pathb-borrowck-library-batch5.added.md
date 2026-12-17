- The Path B borrow checker has contracts for a fifth batch of library calls (`docs/notes/pathb-borrowck.md`, "Library contracts, fifth
  batch"): a `std::vector` built from an `initializer_list` or a pointer range, `_M_range_initialize` and the uninitialized copies
  (`std::uninitialized_copy`, `__uninitialized_copy_a`, `__do_uninit_copy`) for elements that hold no local address (scalars, `std::string`,
  plain structs, vectors of those; a pointer, `std::string_view` or `std::reference_wrapper` element stays refused), `std::exception_ptr`'s
  count operations, and `push_back` of a vector of scalars into a vector of vectors. Three checker-side changes
  in the effects-template code: the `crange` and `ilist` template modes and vectors of plain elements counting as plain.
