- mrbbc: a builtin called with a splat of arguments that had no form of its own was refused (`a.first(*n)`,
  `a.last(*n)`, `[1, 2].join(*args)`, `"abc".include?(*a)`, `s.center(*w)`); it is now lowered as the call of each count
  the Array may have, none to four (`SPLAT_COUNTS`). A builtin of two or more arguments sent by a name known only at
  run time (`[1].public_send(name, *[0, 5])`, `send(name, 1, 9)`, `__send__`) raised NotImplementedError; the runtime
  now calls it by the name and the count (`NAMED_MORE`: `insert`, `fill`, `slice`, `values_at`, `fetch`, `[]`, `[]=`,
  `sub`, `gsub`, `tr`, `center`, `ljust`, `rjust`, `index`, `rindex`, `byteslice`, `between?`, `clamp`, `push`, `dig`,
  `concat`, `unshift` and a few more).
