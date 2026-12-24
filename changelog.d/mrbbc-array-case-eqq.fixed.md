- mrbbc: `Array#===` is `==`, so `case [1, 2] when [1, 2]` matches (it tested the elements, which only `when *list`
  does), and `when *list` calls a program class's own `===`.
