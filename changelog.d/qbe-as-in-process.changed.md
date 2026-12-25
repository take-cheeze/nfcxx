- nfcast-rb's compiled tier uses `qbe-as` and `ld` in place of `cc -shared` (7 ms instead of 18 for a small program). `cc` gets
  what `qbe-as` refuses; `NFCAST_RB_AS=cc` turns it off.
- Path B's file-scope `asm` no longer puts a NUL byte into its assembly output.
