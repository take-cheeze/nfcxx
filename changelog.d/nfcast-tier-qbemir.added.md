- nfcast's C tier (`lib/ast`) can make its code in process through qbemir (opt-in: `TierOptions::route = QbeMir` or
  `NFCAST_TIER_JIT=qbemir`): a child process (Path B's compiler alone, without the rest of the driver and without the IR passes)
  writes the unit's QBE IL and the host compiles it with MIR; no QBE, assembler, linker, shared object or `dlopen`. The IL and
  the machine code are cached. A compile goes from 0.7 s to 0.2 s for a small kernel and from 1.5 s to 0.4 s for a unit of 24
  functions; MIR's code is slower than QBE's on loops, and `TierOptions::upgrade` (`NFCAST_TIER_UPGRADE=1`) builds the shared
  object in the background and switches to it. A unit the route does not take (no `libqbemir.so`, a profile build, IL that
  qbemir or MIR's inliner cannot take) is built by `nfcxx -shared` as before. `NFCAST_TIER_DEBUG=1` prints the latency of each
  compile and load. `tests/ast/tier_qbemir.sh`, `tests/ast/tier.cpp`; `docs/notes/ast.md`, "In process through qbemir".
