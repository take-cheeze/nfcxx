- `-fborrowck` no longer misses the array of an `std::initializer_list` that is assigned from a braced list (`l = {n, 2};`), a temporary
  with constant parts (`P{n, 2}`), or a local's address returned inside a struct, a lambda or an `initializer_list`. A `volatile` local
  in one function no longer leaves the whole file unchecked.
- `-fborrowck` checks functions that return a pointer into an `std::initializer_list` parameter, and reports a call that passes a list
  whose array has ended. A compound literal in an arm of `?:` is no longer reported as ended.
