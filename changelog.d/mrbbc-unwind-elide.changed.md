- mrbbc: widen `method_cannot_unwind` via recursive cycle-safe propagation (`send_name_cannot_unwind_rec` /
  `method_cannot_unwind_rec`) over non-block, non-splat, non-keyword sends whose candidate bodies all prove non-unwinding
  (plus `inline_binary` sends when `coerce`/`==` are not overridden). Elides redundant unwind checks at both
  `mrbbc_find_and_call_nb` and direct/builtin call sites.
