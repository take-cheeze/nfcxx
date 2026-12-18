- mrbbc: a `to_enum` / `enum_for` Enumerator kept in a variable or passed on works, for a String's `scan` and for a program
  method that yields (it was an eager Array, or a NotImplementedError for `scan`). The runtime's Enumerator object keeps the
  receiver, the name and the arguments; `each` and `map` run the method with the block (so `e.map { Regexp.last_match.dup }`
  sees `$~` of each match, and side effects interleave with the block), and `to_a`, `first`, `take`, `select`, `count`,
  `each_with_index`, `with_index`, `inject`, `zip`, `include?`, `next`, `Array(e)` and a splat run on its values. `size` is
  nil as CRuby's. `next` collects the values at the first call (`docs/notes/discourse-closed-world-audit.md`).
