- Path B borrow checker: a lambda that captures `this` (`[this]`, or `[&]`/`[=]` naming a member) now has a closure layout, with the
  captured object marked as a reference member, so a library algorithm with a `[this]` comparator or predicate, a `std::function`
  over such a closure and a local closure of a member function are checked instead of refused. A `std::function` that holds `this`
  still cannot be returned, stored in a member, a global, a container, the heap or an exception, or passed to a callee that may
  keep it (`tests/pathb-borrow/closures2/`).
