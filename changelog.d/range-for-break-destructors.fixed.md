- `break` out of a range-based `for` runs the destructors of the range and its iterators, with both backends (the fix is in `3rd/edg`):
  they were skipped, so a loop over a container returned by value leaked it. `tests/cases/range_for_break_dtor.cpp`.
