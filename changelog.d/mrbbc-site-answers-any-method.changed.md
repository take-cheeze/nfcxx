- mrbbc runtime: a send site that sees several classes now takes from the shared table (`site_answers`) the methods that a cell does
  not hold in its fast form too (an accessor, an alias, a `define_method` body, a call with keywords, a private method), the
  program's methods of core classes under a builtin's name and the aliases of builtins (`blank?`); `mrbbc_find_ic` takes a fast cell
  for another object of the same class in place; and `has_ancestor` keeps its answers for a method epoch. On the pinned Discourse
  world the full lookups of a warm round of 32 pages fall from about 10,000 to about 1,500. The time of a round does not change
  by more than the noise of the measurement (see `docs/notes/mrbbc-pathb.md`).
