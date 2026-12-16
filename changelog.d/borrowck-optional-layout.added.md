- Path B borrow checker: the C++ front end gives `std::optional<T>` and every struct that holds one a semantic borrow layout
  (a non-POD base's `__b_N` copy without tail padding is described as the base itself when no member reuses its padding;
  the payload union stays padding, so a payload is never claimed initialized). Contracts that name such a struct, such as
  `std::vector<S>::operator[]`, are now usable; `tests/pathb-borrow/members/optional_*.cpp`,
  `tests/pathb-ir/borrow/optional_layout.cpp`. `NFCXX_LAYOUT_DEBUG=1` prints why a struct got no layout.
