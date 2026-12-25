- qbemir, tiering: with `QBEMIR_TIERVALUES=1` the sljit tier samples a hot function's integer arguments at four
  entries before the tier-up (in the entries' out-of-line code: nothing is added to a call), and the tier-up makes a
  version of the function for the values that never changed, where a loop compares the parameter with constants or
  branches on it; the entry tests the arguments and falls back to the function's own body. Off by default: MIR folds
  the branches (10.8 million instructions instead of 24.7 on the kernel) but the time is within noise (7.0-7.5 ms
  against 7.4-7.6 ms), and it folds no arithmetic. `tests/qbe-mir/tierprof.sh`, `tests/qbe-mir/il/prof_values.ssa`;
  docs/notes/qbe-mir.md, "Profile-guided tier-up".
