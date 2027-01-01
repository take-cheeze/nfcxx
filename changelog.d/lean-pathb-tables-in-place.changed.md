- Lean frontend: `mkArray n v` is one allocation; the projections of a structure are brought together at the first
  one, so that `{ p with a := { p.a with arr := p.a.arr.set! i v } }` updates the array in place when `p` is
  exclusive (it copied it every time); and `List.foldl` with a function value hands its accumulator over, so a
  fold that updates an array no longer copies it at every step. With the tables of `lean/Autograd` made by
  `mkArray` and its sets of names each in a function of its own, a call of the proved autograd on the test slices
  takes 54% fewer instructions (20 rounds over the 57 cases: 2.548 to 1.160 billion), with the same answers.
  docs/notes/lean-pathb.md, "Tables of 4096 buckets".
