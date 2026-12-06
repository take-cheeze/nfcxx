- lean-pathb: cheaper freeing. Dead pure ops (unused closures, constructors, builder calls) are dropped before
  lowering, small strings come from a cell pool, constructor and closure cells go back to their pools without a
  general-purpose path, arrays grow to at least 8 slots, and `String.data` decodes ASCII directly
  (`thread_local_init.ir`: about 360 → 292 ms; 22% fewer instructions). `docs/notes/lean-pathb.md`.
