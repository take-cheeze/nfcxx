- The Rust borrow check no longer reports a loan conflict for writing through a `&mut` slice in a loop that calls
  `s.len()`, and no longer fails on a borrowed `[T; 0]`.
