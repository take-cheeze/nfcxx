- Lean front end, proved lowering (`lean/PathBProved`, docs/notes/lean-pathb.md "A proved lowering"): arrays are in
  the fragment. An array is a value of the model (`Val.arr`, the list of its elements) and `Array.mkEmpty`,
  `mkArray`, `push`, `pop`, `size`, `get`, `getD`, `get!`, `set`, `set!`, `swap`, `toList`, `a[i]?` and `a[i]!` are
  helpers that are functions of values, as the string helpers are; this trusts that the runtime's update in place
  is not observable (the reference-count discipline), as it was already for every function outside the fragment.
  Also taken: `UInt8`/`UInt16`/`UInt32` literals, `ofNat` and comparisons, `=` and `<` on characters as values, the
  bit operations on `Nat`, `<|>` on `Option`, `String.push`. Functions written by the proved lowering in the four
  exports: 1678 of 1745 (before: 1560); 60 of the 67 left are `IO` actions. The statement of
  `compileProg_correct` is unchanged.
- `PathBProved.Enc` (how a Lean value is a value of the dump: `Nat`, `Bool`, `String`, `Int`, `Unit`, `Option`,
  `Prod`, `Except`, `List`, `Array`) and `PathBProved.Helpers prim` (what each helper of the runtime computes; the
  hypothesis of the theorems that use one).
- `pathb_proved_theorem FN in PROG as NAME` now also proves functions with structures and other non-recursive
  inductive types (it derives their `Enc`), `Option`, lists, strings, `Int`, arrays, helpers of the runtime, calls
  of functions that already have a theorem, and functions that call themselves by induction on a `Nat` or a
  `List` argument; it refuses the others by name with the reason. `pathb_proved_theorems PROG` runs it over a whole
  export. Fixture `tests/lean-pathb/proved/Arrays.lean` (18 generated theorems, five refusals).
