- Path B borrow checker: a system-effects template that returns an alias of an element (`std::vector<T>::operator[] const`) is no
  longer applied to a function whose result is not a pointer (`std::vector<bool>::operator[] const` returns a `bool`), which made the
  program malformed IR (exit 2) once `std::vector<bool>` had a borrow layout; the call is refused instead
  (`tests/pathb-borrow/members/vector_bool_value_result.cpp`).
