- Borrow checker: reference members of a closure passed by value (`map1(a, [&](unsigned v) { return v + k; })`) and of a
  struct in external memory (reached through a pointer parameter, a function that has no summary) are tracked instead of
  refused (`reference member of unknown pointer provenance`, `of untracked memory`). A `(held K OFF MODE)` effect may name a
  `(byval T)` argument: the callee's copy holds the caller's pointers, the caller checks the access through its own copy's
  members; a struct in external memory refers to external memory. A struct that may be local keeps its member's loan, and
  must-reject tests (`tests/pathb-borrow/refmembers/`) cover a member bound to a local that is returned, escapes or dies.
  A held write through a by-value closure's member, or any held effect on external memory, is refused when another argument
  may reach the same caller memory (two external pointers that alias); `tests/pathb-borrow/refmembers/hole_*.cpp`.
