- bc2cpp drops the overflow arm of an `x + k` / `x - k` Fixnum step when a compare
  bounds `x` on every path to it (`while i < n; ...; i += 1` with `n` a literal,
  an integer constant or an Array's size), so a guarded loop counter is one word
  add (FIXNUM_GUARD_BOUNDS; `BC2CPP_FIXNUM_GUARD_BOUNDS=0` keeps every check).
