- mrbbc runs a program's subclass of Array (`class PySet < Array`): new, initialize, class, is_a?/===, dup and the
  subclass's own methods follow the instance's class, which only such an Array stores (the Array layout is unchanged).
  `Array#reverse!` and `String#reverse!` are lowered too.
