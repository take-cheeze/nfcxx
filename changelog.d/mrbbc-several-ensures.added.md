- mrbbc lowers two or more `ensure` clauses in one method, block or main program (sequential, nested in a body or a
  clause, inside a rescue inside another), with CRuby's order on a normal exit, a raise, return, break and next: each
  ensure is a protected region of its own whose clause runs before the held exit goes on. `$!` and a bare `raise` in such
  a clause are still refused.
- `instance_exec` and `proc.call` with keyword arguments: a block's keyword parameters take them, and a Method block is
  called with them on its own receiver. `obj.singleton_class.prepend(M)`: M's methods go before obj's singleton methods,
  and a `super` in them goes on to those, then the class.
- Array `sort!`, `push(*ary)`, `sample` and `sample(n)`, Kernel `rand` (none, an Integer, a Float or an Integer Range), and
  `class_variable_get`, `class_variable_set` and `class_variable_defined?` (also as self calls) are lowered.
