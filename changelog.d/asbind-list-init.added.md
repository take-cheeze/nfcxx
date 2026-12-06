- nfcasbind (`lib/asbind`): list initialization. A constructor taking a `std::initializer_list<E>`, a
  `std::span<const E>` or a `std::vector<E>` is the type's list constructor (`Poly p = {1, 2, 3};`) or, for a reference
  type, its list factory (`Bag@ b = {1.5, 2.5};`), its elements copied out of the engine's list buffer; an
  `std::initializer_list` one takes up to `NFCASBIND_LIST_MAX` (16) values (`tests/angelscript/lists.cpp`).
