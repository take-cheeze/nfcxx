- mrbbc: under `MRBBC_GC_CONSERVATIVE` the pool rebuilds its free lists after each collection, coalescing free cells and
  returning empty chunks to malloc, splits a bigger free cell before taking a new chunk, and sweeps by its live bits, so
  an object header has no list link.
