- mrbbc: `-DMRBBC_RC_CYCLES=1` reports, at each collection, the dead objects that refer to each other in a cycle (garbage that
  reference counting alone never frees), as their edges (`Class -@ivar-> Class`, a block by its `mrb_b<id>`), each shape once
  when first seen and all with their totals at exit. Works with any collector but MMTk. `tests/mrbbc/runtime/cycle_test.c`.
