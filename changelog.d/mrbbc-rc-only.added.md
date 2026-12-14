- mrbbc: `-DMRBBC_RC=1` builds the runtime to reclaim memory by reference counting alone, with no tracing collection (the
  lowering takes `--rc-counts`, which `tests/mrbbc/lower/run.sh` and bc2cpp's backend pass for it). An object with no count is
  freed at the next drain unless a root (a frame, a protected value, a runtime global, a native mark callback) holds it; its
  children are released through a worklist, so a long chain is freed without recursion. Ruby cycles leak.
  `-DMRBBC_RC_TRACE_BACKUP=1` keeps the tracer as a backup that frees what the counts miss, and with `-DMRBBC_RC_CHECK=1`
  aborts on "RC early free" when the counts would free an object the trace reaches. `MRBBC_GC_STATS=2` reports the objects
  freed by count and by the trace. Range, Complex and MatchData fields, a Hash's default and splat argument vectors are now
  counted holders.
