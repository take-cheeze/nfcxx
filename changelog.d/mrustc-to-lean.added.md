- `scripts/mrustc-to-lean.rb`: the functions of a borrow-checked Rust program as pure Lean definitions, from mrustc's MIR, with
  `&mut` parameters as values handed back and loops by `partial_fixpoint` (`docs/notes/mrustc-lean.md`, `tests/mrustc-lean`).
- `lean/RustModel`: the result type of those definitions (value, panic or divergence), specifications of the operations
  that can fail, and the `progress` tactic that steps through a translated body.
- `scripts/mrustc-lean-loans.rb`: the translator checks the loans of what it translates itself, a second check beside
  `pathb-borrowck` (`tests/mrustc-lean/loans.sh` compares the two on the borrow cases).
