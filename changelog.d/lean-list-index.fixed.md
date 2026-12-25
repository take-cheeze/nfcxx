- Lean frontend: `l[i]?` and `l[i]!` of a `List` read the list; they were compiled as reads of an `Array`, giving a wrong
  element or a crash.
- Lean runtime without GMP: `Nat` wrapped around at 2^63 and `Int` ended the program beyond 64 bits. Both are exact at
  any size now, on integers of the runtime's own.
