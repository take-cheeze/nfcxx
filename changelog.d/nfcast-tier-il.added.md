- nfcast tier: a route with no child process, `TierOptions::Il` (`NFCAST_TIER_JIT=il`, opt-in). The tier writes a unit's Path B
  IL itself from its typed lowered form (`lib/ast/nfcast_tier_il.hpp`, with the operators of `nfcast_tier_rt.h` written in
  place) and `tools/pathb-jit` compiles it in the host: no C++, no front end, no compiler on the machine. A unit is callable
  0.35 ms after it is asked for (183 ms on the pathb-jit route, 715 ms on the default one, on the same loaded machine), a run
  with an empty cache takes what a warm one takes, and the code is as fast as the other routes' or faster (`tables` 0.24 s
  against 0.44 s). It covers every unit the tier makes; a unit it does not take is counted in `tier_il_fallbacks` and goes to the
  pathb-jit route, and from there to the shared object. `tests/ast/tier_il.sh`, `tests/ast/cases/tier_edges.lua` (every operator
  over the edge values of both kinds of number, in every typing), a section of `tests/ast/tier.cpp`
  (docs/notes/ast.md, "The IL written by the tier").
