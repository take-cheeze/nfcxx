- mrbbc lowers more forms of the Discourse census: a return in a block of a class body (CRuby's LocalJumpError, or a
  return from the `lambda { }` it is in, and the return of the method a `define_method` block defines), `**obj` of an
  object with to_hash (CRuby's conversion), a yield in a block at any depth, `$?` (nil: a lowered program starts no
  process), a `->` lambda with `return` or `break` that reads its creator's locals (with the lambda's arity, and no splat of
  one Array argument over a lambda's parameters), and a block's own `&b` parameter (handed by `pr.call(args) { ... }`).
  LocalJumpError is now a rescuable class. The census's own forms go from 20 to 2 (15291 refusals to 15273; mrbbc's own
  1146 to 1128).
