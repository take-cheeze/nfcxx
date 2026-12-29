- Lean front end: the proved lowering (`lean/PathBProved`) now covers a closure that is called (`apply`, with a
  meaning for a closure that gets too few, enough or too many arguments), a function on more arguments than it takes,
  `==` and `!=` through an instance, `¬`, `Unit`, the `Except` monad dictionary as the exporter resolves it, the
  instances that are erased or are closures of the exporter's wrappers, and more helpers on strings. The statement of
  `compileProg_correct` is the same. It writes 524 of the 580 functions of the checker's export (333 before), 283 of
  300 of `lean/Arith` (244), 606 of 671 of `lean/Autograd` (391) and 183 of 194 of `lean/Vision` (135); the
  exporter's text was the same string for every one. Of the 149 functions left, 112 use arrays.
  `tests/lean-pathb/proved/Wider.lean` proves twelve more functions back to their Lean definitions, and
  `pathb_proved_theorem FN in PROG as NAME` states and proves that theorem by itself for a function on numbers and
  booleans without calls.
