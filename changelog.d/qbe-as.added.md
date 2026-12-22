- `NFCXX_PATHB_AS=qbe-as` assembles Path B's x86-64 Linux objects with nfcxx's own assembler, `tools/qbe-as`, whose objects match
  GNU as's; a file it does not take goes to `cc -c` as before.
