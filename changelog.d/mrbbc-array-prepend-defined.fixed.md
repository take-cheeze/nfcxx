- mrbbc: `Array#prepend` and `unshift` work when the program defines a `prepend` or `unshift` of its own (the program's method
  for its own receivers, the Array's for an Array), and a Symbol block of `one?` or `all?` on an Array
  (`reject(&:one?)`) is lowered.
