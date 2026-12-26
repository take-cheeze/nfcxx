- nfcast tiers: `??`, compound assignment to a computed key and reads of a named vararg compile. `x ?? y` is `x` for a number
  (in the JIT a nil table element or vararg gives `y`); the key of `hist[i % 16 + 1] += 1` is a hidden slot the JIT keeps in a
  register and writes back at a deopt; `args.n` and `args[k]` of `...args` read the frame's extra arguments (the JIT with any
  integer key, the C tier's loops with a constant one). Safe navigation is still interpreted. `tests/ast/bench/ext.lua`: 0.79 s
  interpreted, 0.08 s in the JIT (docs/notes/luajit.md, "The tiers").
