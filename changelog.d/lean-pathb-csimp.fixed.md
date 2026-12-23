- Lean frontend: the exporter applies `@[csimp]` replacements, as Lean's own code generator does, so `List.map` and
  the like compile to their tail-recursive forms instead of one stack frame per element. The proved autograd keeps
  its adjoints in a list and runs `bwd` as a loop proved equal to it (`bwd_eq_bwdTR`); it now does a 3000-node
  program in a 256 kB stack, which is what running inside a WebAssembly host (Pyodide) takes.
  docs/notes/lean-pathb.md, "Depth without a thread".
