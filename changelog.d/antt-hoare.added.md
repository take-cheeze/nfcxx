- antt: verification conditions for the IR subset (`antt/src/Hoare.antt`): `wp k p Q s` for a loop-free body, with `wp_sound` and `run_sound`
  (a proof of `wp` is a proof of what the run returns, for any fuel). The proofs of `clamp` and `twice` now go through it, and a third
  function of another shape, `max3` (two branches in a row), is verified from its C++ source with `scripts/antt-verify.rb`. `antt-ir.rb`
  reads `(block ...)` in place. Loops need an invariant rule and are not in `wp` yet (`wp` of a loop is ⊥). `tests/antt/run.sh` step 9.
