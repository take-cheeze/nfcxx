- lean-pathb: cheaper freeing. Dead pure ops (unused closures, constructors, builder calls) are dropped before
  lowering, small strings come from a cell pool, constructor and closure cells go back to their pools without a
  general-purpose path, arrays grow to at least 8 slots, and `String.data` decodes ASCII directly
  (`thread_local_init.ir`: about 360 → 292 ms; 22% fewer instructions). `docs/notes/lean-pathb.md`.
  A freed cell of a page other than its class's current one now always goes back to that page (`CELL_HOT_FREES`
  0), which keeps allocation sequential: 4-5% faster on one large file and on several.
