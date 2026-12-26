- `-fborrowck` reports `*o` and `o->` of a `std::optional` that is empty on every path there (`empty-optional: o`): one declared with no
  value, after `reset()` or `= std::nullopt`, a copy of an empty one, or where a test such as `!o` has just said so.
