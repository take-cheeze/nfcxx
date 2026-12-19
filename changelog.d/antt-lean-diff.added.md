- antt: `tests/antt/lean_diff.rb` runs the IR of `clamp`, `twice`, `max3`, `mul3` and `sum5` in the Lean semantics (`nfcxx_ir run`, through a `main` that
  calls each with chosen arguments) and states the same runs in AnTT with Lean's values, proved by `refl`: the two semantics agree on 27 runs (wrapping,
  branches, loops). `tests/antt/run.sh` step 12 also checks that `nfcxx_ir check` and `roundtrip` accept an IR with `(contract ...)` forms; both skip
  without the Lean checker.
