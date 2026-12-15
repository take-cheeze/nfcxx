- mrbbc: under `MRBBC_GC_CONSERVATIVE` the pool rebuilds its free lists after each collection (coalescing free cells, returning
  empty chunks to malloc), splits a bigger free cell before taking a new chunk, and sweeps by its live bits, so an object
  header has no list link (8 bytes instead of 12 on a 32-bit target). A bare-metal build records 32 nested == pairs, not 256.
