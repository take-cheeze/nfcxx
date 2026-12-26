- nfcast's loop JIT appends to tables and grows them in its machine code: a store outside the array part (`t[#t + 1] = v`,
  `t[i] = v` one past the end, a key of the hash part) is done in place when the array part has room and by the interpreter's
  own `Table::set_int` otherwise, where it was a deopt per store, and `#t` of a table is compiled. A loop that can allocate has
  the interpreter's safe point at its loop edges: the collector runs there and "not enough memory" is raised at the same
  iteration as in the interpreter. `NFCAST_GC_STRESS=1` puts the safe points in every loop and collects at each. A loop also
  has up to four versions of its code, one per kind of its locals and of the elements it reads, so `dot(ai, af)` after
  `dot(af, af)` runs in machine code instead of failing the entry guard. `Stats` gains `jit_grows`, `jit_safepoints` and
  `jit_versions`, which the driver's `--stats` prints on a `jit-alloc:` line. JIT alone, gcc: `tests/ast/bench/tables.lua`
  0.28 s to 0.11 s, the new `tests/ast/bench/append.lua` 0.25 s to 0.09 s (docs/notes/ast.md, "Allocation and safe points",
  "Versions"). `FUZZ_TABLES=1` gives `tests/ast/fuzz_tier.sh` loops that append and store into tables.
