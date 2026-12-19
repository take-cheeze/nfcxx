- Path B borrow checker: `std::vector<T>` iterators and range-based `for` over a vector are checked.
  `scripts/pathb-containers.effects` gives `begin()`/`end()`/`cbegin()`/`cend()` and the `__gnu_cxx::__normal_iterator`
  operators (`*`, `->`, `[]`, `++`, `--`, `+`, `-`, `+=`, `-=`, `base()`, the comparisons and the constructors)
  contracts, so an iterator holds its vector's loan: a `push_back` while an iterator is still used, or an iterator used
  after its vector ends, fails the build. New contract forms: `(into K OFF SOURCE)` (a pointer an argument holds after
  the call, such as the iterator `begin()` returns through the caller's buffer), `(loaded K OFF)` (the object a held
  pointer points into), `(uses K OFF)` (a held pointer used as a value), the `advance` argument effect (a write that
  keeps held pointers in their objects) and address-only `(owned K addr)` sources (the end iterator, which the checker
  refuses to dereference). A `system-effects` template may take an `sret` parameter, and `(MODE "PREFIX")` arguments.
- Path B borrow checker: a mutation of an object through a loan (a `push_back` through a `std::vector &` parameter) ends
  the owned pointers that loan gave (`data()`, `operator[]`, iterators), which were accepted as still valid.
- Path B borrow checker: the dataflow fixpoint visits a function's nodes in reverse postorder and skips re-joining
  entries both sides agree on, so a large function with loops (now reached past its iterator calls) is checked in a
  fraction of the time.
