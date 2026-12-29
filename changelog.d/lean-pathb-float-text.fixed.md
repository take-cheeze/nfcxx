- Lean frontend: a `Float` is written as Lean writes it. `toString` gave `%g` (`0.428571` happened to agree, `1.5`
  did not: Lean prints `1.500000`); it is `%f` now, with `NaN`, `inf` and `-inf`, and `repr` of a `Float`, which was
  refused, is lowered (`tests/lean-pathb/diff/Show.lean` compares about 4,700 values with `lean --run` on each of its arguments).
