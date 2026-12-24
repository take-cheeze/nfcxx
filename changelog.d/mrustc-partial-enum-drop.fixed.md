- Rust programs built through mrustc drop what is left of an enum after a `match` arm moved part of it (`match o { Some(v) if c => take(v), _ => 0 }`
  leaked `v` when `c` was false), and `r = &mut *r` compiles.
