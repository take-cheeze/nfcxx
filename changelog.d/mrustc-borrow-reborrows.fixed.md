- Rust borrow checking (`scripts/mrustc-borrowck.rb`) gives a borrow through a reference a loan of its own: `&mut s.x`
  through a `&mut S` parameter, or through a local reference, is a `reborrow`, a child of the loan the reference holds.
  Two `&mut s.x` through one `&mut S` were accepted (rustc E0499); they, `&mut s.x` with `&s.x` (E0502), a write to `s.x`
  while `&s.x` is live (E0506), a write to `s.y` while the result of `get(s)` is live (E0506) and `g(s)` while a field is reborrowed are now errors. The checker takes `"*%N"`, a pointer
  parameter's region, as a reborrow's parent, and summary inference reports a body's reborrow conflicts instead of
  ending at an `external` argument (`docs/notes/pathb-borrowck.md`, "Reborrows through a pointer parameter").
