- lean: the statements of 89 proved theorems (NfcxxIR, PathBProved, Autograd, Arith, Vision) and the axioms under their proofs are locked in
  `lean/Spec/statements.txt`; `tests/lean/statements/run.sh` (in the `lean` workflow) fails when a statement gains a hypothesis,
  loses strength, becomes an axiom, or its proof rests on more than Lean's own axioms, and checks `lean/Spec/Witness.lean`: the
  hypotheses of `backward_correct` that no run-time check establishes can be met. After Unute (arXiv 2612.42643).
  `lean/Spec/README.md`.
