- mrbbc `VEC_LOOPS`: the block of `times`, `upto`, `each` (of an Array or a Range), `each_with_index` and
  `each_index` is read as a loop's body where it is one run of instructions, and its first iterations run as chunks in
  the creator's frame; the iterator calls the block for the rest. `n.times { |i| c[i] = a[i] + b[i] }`, a dot product
  with `each_with_index` and a sum with `each` over 4,096 items: 2.7 s to 0.13 s.
