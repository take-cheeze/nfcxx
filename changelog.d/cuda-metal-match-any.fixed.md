- `NFCXX_CUDA_TARGET=metal`: `__match_any_sync` gave wrong masks. A launch
  that Metal cannot run (too much shared memory, too large a block) now says why.
