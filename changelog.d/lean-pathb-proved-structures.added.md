- Lean front end: the proved lowering (`lean/PathBProved`) now covers constructors and their fields, `cases` on an
  inductive type, join points, partial applications, erased arguments, string literals and the helpers of the runtime
  that are functions of values (`++` and `=` on strings, `++` on lists, the `Int` operations, `≤` on numbers,
  `toString` of a number). A value is a tree, and what a helper computes is a parameter of `compileProg_correct`, as
  what a function outside the fragment returns already was. It writes 333 of the 580 functions of the checker's export
  (7 before), 244 of 300 of `lean/Arith` (3), 391 of 671 of `lean/Autograd` (6) and 135 of 194 of `lean/Vision` (11);
  the exporter's text was the same string for every one. `tests/lean-pathb/proved` proves nineteen functions back to
  their Lean definitions, among them ones on a structure, `Option`, `List` and a string.
