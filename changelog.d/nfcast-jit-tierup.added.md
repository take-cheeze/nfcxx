- nfcast JIT: tier-up to the C tier. With `--jit` and the tier's OSR on, a loop's machine code counts its iterations and, at
  `TierOptions::jit_tierup` (1,000,000; `NFCAST_JIT_TIERUP=n`, 0 for never), leaves so the C tier is asked to compile the loop; the C
  tier's version takes the loop over once it is ready, and the machine code runs it meanwhile (`Stats::jit_tierups`). With the cache
  warm the loops run at the C tier's speed, 1.3 to 3.1 times the JIT's (docs/notes/ast.md, "JIT tier-up").
