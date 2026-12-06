- The Lean IR checker `nfcxx_ir` (`lean/Main.lean` with all of `lean/NfcxxIR`) builds through LeanPathB, Path B and QBE
  (`scripts/lean-pathb-run.sh -o OUT lean/Main.lean main`), and `tests/lean-pathb/selfhost/run.sh` checks that it gives
  the same output and exit status as the lake build on every golden and command (439 runs). Command-line mains exit
  with their UInt32, and an error is an uncaught exception.
- lean-pathb performance: Lean-style owned and borrowed parameters with moves at the last use and a consuming `apply`
  (an Array or String threaded through calls is updated in place: the self-hosted checker went from 13.6 GB to 312 MB on
  a 2 MB input), liveness through join points, in-place `String.push`/`append`, `Char.ofNat` literals folded, page-local
  cell pools, and binary-search switch dispatch in `scripts/pathb-qbe-emit.rb`. `docs/notes/lean-pathb.md`.
