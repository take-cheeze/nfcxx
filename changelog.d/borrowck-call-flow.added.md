- `-fborrowck` finds more lifetime errors that pass through a call: memory that an object's own destructor freed (`for (int x : B(n).r())`,
  a pointer from `o->p` after `o.reset()` or `o.emplace()` of a `std::optional`), a reference to the value of an optional that is empty by
  now, a reference that one object copies from another (`std::tuple<const int &, int> t = std::forward_as_tuple(n + 1, 2)`), and a GNU
  compound literal used after its block.
