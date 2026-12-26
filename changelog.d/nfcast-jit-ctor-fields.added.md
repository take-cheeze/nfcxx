- nfcast's loop JIT makes tables: a constructor with single values and constant names (`{x, y}`, `{x = i, y = 0.5}`, `{}`) as the
  value of a local or of a store, locals that hold tables (`local p = ps[i]`), elements of elements (`g[i][j] = v`), and fields read and
  written (`p.x = p.x + dx`) at the node of the hash part the interpreter's cache names. Each table local is in its frame slot, so
  the collector finds it at the loop's safe points. A table access in a branch that has not run yet no longer refuses the
  loop: the code leaves there once, and the next version has it. JIT alone, pathb: the new `tests/ast/bench/particles.lua` 0.64 s to
  0.17 s, `tests/ast/bench/ctor.lua` 0.67 s to 0.41 s (docs/notes/ast.md, "Tables made in the loop", "Fields", "Cold code").
  `FUZZ_CTORS=1` gives `tests/ast/fuzz_tier.sh` loops that make tables and use their fields.
