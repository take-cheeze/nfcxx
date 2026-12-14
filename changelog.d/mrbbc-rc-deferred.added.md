- mrbbc: `-DMRBBC_RC_DEFERRED=1` (with `-DMRBBC_RC=1`) counts only the heap's edges: frames' slots, heap frames and C
  locals hold no counts, and a drain pins what they hold instead. The lowered code needs no counting hooks
  (`--rc-heap-counts` counts only its own heap stores: an inline instance-variable or Array item store), so the code
  stays the size of a build without counting. The native arena only pins under it. `tests/mrbbc/lower/run.sh` and
  bc2cpp's backend pass `--rc-heap-counts` for it.
