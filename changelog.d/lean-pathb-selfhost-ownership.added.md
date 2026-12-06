- The Lean IR checker `nfcxx_ir` (`lean/Main.lean` with all of `lean/NfcxxIR`) builds through LeanPathB, Path B and QBE
  (`scripts/lean-pathb-run.sh -o OUT lean/Main.lean main`), and `tests/lean-pathb/selfhost/run.sh` checks that it gives
  the same output and exit status as the lake build on every golden and command (439 runs). Command-line mains exit
  with their UInt32, and an error is an uncaught exception.
- lean-pathb performance: Lean-style owned and borrowed parameters with moves at the last use and a consuming `apply`
  (an Array or String threaded through calls is updated in place: the self-hosted checker went from 13.6 GB to 312 MB on
  a 2 MB input), liveness through join points, in-place `String.push`/`append`, `Char.ofNat` literals folded, page-local
  cell pools, and binary-search switch dispatch in `scripts/pathb-qbe-emit.rb`. `docs/notes/lean-pathb.md`.
  Then: scalar facts kept through copies and join points, one-word comparisons against a known scalar, moves into
  constructors and self tail calls, known-constructor projections, inlined cell pools, string capacity, and shared
  string literals (`thread_local_init.ir`: 693 → 597 ms).
  Projections from an exclusive constructor take its fields over without an inc (Lean's expanded reset).
  Constructor cells have a 16-byte header (the tag and field count share the kind's word).
  `Except.bind` continuations at tail position run inline instead of through a closure (`thread_local_init.ir`:
  600 → 400 ms, peak memory 273 → 118 MB).
  Small join points are copied into their gotos, scalar-only slots are tracked through joins and loops, and a
  switch on a known scalar matches the tagged word (8% fewer instructions on the checker).
