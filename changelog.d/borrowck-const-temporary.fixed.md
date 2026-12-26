- `-fborrowck` no longer reports a `const` class temporary that a landing pad destroys in a loop, a `T{}` in one arm of `?:`, two
  temporaries of `a && b` in a loop (all `use-after-drop`), or an iterator that a loop steps with `s = m.find(s->second)` (`loan-already-active`).
