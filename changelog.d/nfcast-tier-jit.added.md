- nfcast's C tier (`lib/ast`) can make its code in process through `tools/pathb-jit` (opt-in: `TierOptions::route = Jit` or
  `NFCAST_TIER_JIT=pathb`): a child process (Path B's compiler alone, without the rest of the driver) writes the unit's IL and
  the host compiles it; no linker, shared object or `dlopen`. The IL and the machine code are cached. A compile of a small
  kernel goes from 0.38 s to 0.16 s, and the code is the default route's. A unit the route does not take (no
  `libpathb-jit.so`, a profile build, IL that pathb-jit refuses) is built by `nfcxx -shared` as before. `NFCAST_TIER_DEBUG=1`
  prints the latency of each compile and load. `tests/ast/tier_jit.sh`, `tests/ast/tier.cpp`; `docs/notes/ast.md`, "In process
  through pathb-jit".
