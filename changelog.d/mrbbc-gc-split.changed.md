- mrbbc: `--gc-split` with `-DMRBBC_GC_SPLIT=1` gives a frame's GC record five words instead of nine unless the frame has a heap
  frame, an open closure list or a rescue (n carries `MRBBC_GCF_TAIL` when it has the tail), and a plain rescue keeps its error in
  a one-pointer slot (`mrbbc_protect_p`, `mrbbc_error_roots_p`, ...) that a raise fills with a malloc'd record and the frame's
  exit frees, instead of a 196-byte record on the stack. Needs `--no-rt-direct` and no source positions or RC counts.
