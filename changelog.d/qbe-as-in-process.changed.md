- qbemir assembles inline asm in process with `tools/qbe-as` on x86-64 (a unit with inline asm links in 0.5 ms instead of 5), and
  nfcast-rb's compiled tier uses `qbe-as` and `ld` in place of `cc -shared` (7 ms instead of 18 for a small program). Both go to
  `cc` for what `qbe-as` refuses; `QBEMIR_AS=gas` and `NFCAST_RB_AS=cc` turn it off.
- Path B's file-scope `asm` no longer puts a NUL byte into its assembly output.
