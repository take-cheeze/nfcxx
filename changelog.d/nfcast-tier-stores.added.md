- nfcast's C tier compiles table stores and `#t`: a kernel or a loop that is taken over may store numbers at integer keys
  (`t[i] = i`, `a[i] = a[i] * 2`, `h[k] = h[k] + 1`, `t[#t + 1] = x`), on the default route and the IL route. Every store goes into an
  undo log first; an abandoned run is undone from it before the interpreter does it again, and a long loop makes checkpoints and goes on
  from the last one. `tests/ast/bench/stores.lua` (new): 2.4 s interpreted, 0.8 s in the C tier, 0.34 s on the IL route
  (docs/notes/ast.md, "Table stores in the C tier").
