- qbemir, tiering: the sljit tier records the target of each indirect call (one slot and a miss count a site), and a
  tier-up rewrites a site with a dominant target in the hot function's unit to a test of the callee and that
  function inlined, the indirect call otherwise (no deoptimization: the test is on the value called).
  `QBEMIR_TIERDEVIRT=0` turns it off. A virtual call kernel executes 38.1 million instructions a call instead of 46.1
  (18 ms against 59 ms), a function pointer kernel 28.1 instead of 34.1. `tests/qbe-mir/tierprof.sh`,
  `tests/qbe-mir/il/prof_devirt.ssa`; docs/notes/qbe-mir.md, "Profile-guided tier-up".
