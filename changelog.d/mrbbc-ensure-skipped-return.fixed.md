- mrbbc: a method that returns from inside `begin ... ensure` no longer reads an unset slot when a call skips the `begin`
  (`if block_given?` around it); such a call could return a stale value.
