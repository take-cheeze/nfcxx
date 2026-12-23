- mrbbc: a `case` on Symbols, Strings, `nil`, `true` or `false` tests its literals in place when the program leaves the core's `==` and
  `===` alone, and so does `x == :name`. A `case` of five Symbols takes 10 ns instead of 86, one of five Strings 21 ns instead of 76.
