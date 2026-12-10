- Profiler: with `NFCAST_TIER_PROFILE=1` and the nfcast JIT sampler on, the per-instruction samples of the JIT's loops are written
  into the profile (chunk tid `0xFFFFFFFB`) and `prof2sql` stores them in `jit_regions` and `jit_insns` (schema version 3),
  joined to the loops' `sites` rows.
