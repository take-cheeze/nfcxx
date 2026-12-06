- mrbbc lowers Ruby 4.0's core `Set` (`Set.new`, `Set[]`, `to_set`, `add`/`add?`/`delete?`, the set operators and
  predicates in CRuby's order, `==`/`eql?`/`hash`, `inspect` as `Set[1, 2]`, frozen Sets, and Enumerable's methods on the
  elements), and `Mutex`/`Thread::Mutex`, `Monitor` and `MonitorMixin` of a program on one thread (`synchronize` releases
  the lock however its block ends; a Mutex's recursive `lock` is CRuby's ThreadError, a Monitor re-enters). The Discourse
  census loses its 34 `to_set` and 55 `synchronize` refusals.
