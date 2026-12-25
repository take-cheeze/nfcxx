- `break` out of a range-based `for` runs the destructors of the range and its iterators (Path B): they were skipped, so a loop over
  a container returned by value leaked it. `tests/pathb-cc/range_for_break_dtor.cpp`.
