- mrbbc: under `MRBBC_GC_CONSERVATIVE` the pool rebuilds its free lists after each collection, coalescing free cells and
  returning empty chunks to malloc, and splits a bigger free cell before taking a new chunk.
