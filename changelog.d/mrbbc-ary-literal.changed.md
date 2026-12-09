mrbbc: an array literal is one allocation of the exact size (its items inline when small), and `[a, b].min` / `.max` of a literal makes no array; `MRBBC_GC_STATS=2` reports allocations by kind.
