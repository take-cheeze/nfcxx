- mrbbc `VEC_LOOPS`: the blocks of `map` and of `sum` (of an Array or a Range) run as chunks too: map's values are
  stored into the Array the iterator is filling, sum's are added to its accumulator. `a.map { |x| x * 2 + 1 }` and
  `a.sum { |x| x * x }` over 4,096 items: 1.84 s to 0.11 s.
- mrbbc `VEC_LOOPS`: `inject`/`reduce` blocks that add to their first parameter (`a.inject(0) { |t, x| t + x }`, of an
  Array or a Range, with or without a start value) run as chunks: 2.77 s to 0.07 s for a sum and a dot product over
  4,096 items.
