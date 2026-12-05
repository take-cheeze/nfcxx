- mrbbc lowers more of the catch tables Discourse has: a rescue in a class body (including `defined?(Const)`), a rescue
  inside an ensure in a block, an `else` clause and a bare `raise` in a rescue inside an ensure, an ensure combined with
  further rescues (in its body, its clauses, before or after it), a `retry` from a rescue nested in the clause it retries,
  and an ensure in a loop that ends its method. A bare `super` in a method with rest, post or keyword parameters is
  lowered as mruby 4.0 rebuilds its arguments, and a splat with keyword arguments is passed to program methods. The Discourse
  census goes from 15555 refusals (mrbbc's own 1403) to 15383 (1241).
