- mrbbc: under the reference-count verifier (`--rc-counts`), leaving a frame releases the counts its slots hold, and a store or
  call that overwrites a register releases the value it replaces. A heap frame that a closure keeps keeps its locals and
  releases its temporaries, which breaks the frame ↔ Proc cycle of a block kept in a temporary (`loop { }`). Values that
  only passed through registers now reach a count of zero, so `MRBBC_RC_FREE` frees a loop's garbage by count, and the
  verifier reports a single dropped count (`tests/mrbbc/runtime/rc_neg_test.c`). `MRBBC_GC_STATS=2` reports the objects
  freed by count.
