- CI: the short suites share legs. In the `test` matrix (`.github/ci-test-matrix.yml`) cases join driver options, `--cosmo`
  and ASan join multi-TU and EH, real-world joins C++ modules, the CIL/PTX leg runs nfcpoly Go under ASan, and mruby scripts
  run with lean-pathb (5 legs fewer); `pathb-test` runs Path B stages 1-2 with the C++11/C++14 probes, and arm64 has one leg
  (7 legs fewer per full PR in all). Each of these ran 1-3 min of tests behind ~1-1.5 min of checkout and cache restores and
  waited 30-50 min for a runner. The required check, `build-and-test`, reads the leg names from the matrix, so it is unchanged.
- CI: the macOS arm64 Path B probe runs as non-gating steps of the macOS Path B leg, on the EDG, QBE and harness that leg
  restores from its caches (the probe's own job built all three from scratch, ~5.5 min of a ~9 min job, on a macOS runner);
  the mrbbc value 16 leg runs with value 4 (about 5 and 9 min; the value 8 leg takes about 17).
- CI (Hexagon): the linux_hexagon target and Path B HVX checks run in the `hexagon` job (each was a job of its own, ~1.5 min
  of the same checkout, toolchain, mruby and clang-19 set-up for 10-15 s of tests); `!cancelled()` keeps a failed group from
  hiding the next.
- CI (Real-world): SDCC runs in the Lua/TinyCC/CoreCLR GC/ASTro shard (about 5 and 17 min; the doctest shard takes about 22).
