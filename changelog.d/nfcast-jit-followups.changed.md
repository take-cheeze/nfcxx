- nfcast JIT: the perf jitdump (`NFCAST_JIT_PERF=dump`) carries a debug-info record per loop, so `perf annotate` shows Lua lines;
  the tier's compiled functions are named in the profile (`nfcast_tier:<chunk>:<line>:<function>`) instead of what `dladdr`
  guesses; and the encoder leaves out a load that follows a store of the same word from the same register (about 5% on a loop with
  a branch on the value just computed).
