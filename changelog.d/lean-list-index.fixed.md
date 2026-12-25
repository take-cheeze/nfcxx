- Lean frontend: `l[i]?` and `l[i]!` of a `List` read the list; they were compiled as reads of an `Array`, giving a wrong
  element or a crash. `String.toInt?` reads -2^63 without GMP.
