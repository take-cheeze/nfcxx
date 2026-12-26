- `tools/pathb-jit`: an opt-in profile. With `pathb_jit_profile` each function counts its entries, and with `PATHB_JIT_LOOPS` the rounds of its loops, and calls the
  host when the count runs out; with `PATHB_JIT_SITES` it records what its indirect calls call. An entry costs six instructions and a loop's round one to three
  (`docs/notes/pathb-jit.md`, "Profile").
