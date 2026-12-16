- Borrow checker: contracts for `std::deque<T>` (element access, push/pop at both ends, insert/erase, iterators, copy/move,
  swap; every mutator takes the deque exclusively), for the vector members first-party code still had refused (pointer
  elements that are external or null, `std::string` and plain-struct `push_back`/`emplace_back`, `insert`, `erase`,
  `vector(n, value)`, copy and move construction and assignment, `assign`, `resize(n, value)`), and a `keep` argument
  form (`scripts/pathb-containers.effects`, `tests/pathb-borrow/deques/`). `std::array` stays refused.
