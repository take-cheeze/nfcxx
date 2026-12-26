- `tools/pathb-jit`: a loop that runs long goes over to new code (`pathb_jit_osr`, `pathb-jit --osr SIZE`), what `pathb_jit_tier` makes comes from the code cache the
  next time, functions that are not exported can have slots (`pathb_jit_slots(j, 2)`), and `pathb_jit_auto` (`pathb-jit --auto`, `--auto-thread`) does the counting and the
  compiling again by itself, in a thread of its own if asked. The first call of `kfib(32)` takes 5.3 ms with it in the place of 9.1. All of it is off by default
  (`docs/notes/pathb-jit.md`, "Into the new code from a loop" and "By itself").
- `tools/pathb-cg`: a function whose last block jumps back with values in registers could get wrong moves on the edges into its loop. `tests/pathb-jit/fuzz.sh`, new, found it.
- `tools/pathb-jit`: with Mach-O objects and `pathb_jit_slots`, a jump table led into the function's stub. `tests/pathb-jit/run.sh` never saw a wrong output or a crash of a
  test that has an expected output; it does now.
