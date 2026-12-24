- Rust borrow checking missed an error where a loop makes a borrow again while a local still holds the one of an earlier
  round (`for .. { let q = &mut t; if c { p = q; } }` with `p` used later).
