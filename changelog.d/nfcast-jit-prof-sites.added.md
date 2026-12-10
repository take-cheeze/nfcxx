- Profiler: with `NFCAST_TIER_PROFILE=1` and `--jit`, each run of an nfcast JIT loop is an enter/exit pair at a site named
  `nfcast_jit:<chunk>:<line>:<kind>` in the profile and in `prof2sql`'s `sites`. The runtime gains `__nfcxx_prof_name` (name a
  site that no symbol names) and `__nfcxx_prof_chunk` (write a caller's chunk under a reserved tid).
