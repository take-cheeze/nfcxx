- CI: the two longest Linux legs are split. Path B stage 3 (47 min) is three legs: translation validation with hosted Path B,
  the JIT suites, and the code generator's other targets with debug information and the vectorizer (about 19, 17 and 15 min).
  The closed world prelude's programs (`mrbc-rb (prelude)`, 30 min) are two shards (`MRBBC_PRELUDE_SHARD=I/N` of
  `tests/bc2cpp/mrbbc_prelude.rb`). The longest Linux leg of a run is then about 26 min.
- CI: the `mrbbc` legs keep the native C emitter (`pathb-c-emit`) in a cache of its own. It is in no other cache, so each of
  the 6 to 11 legs of a run compiled it, about 85 s each, also when nothing it is built from had changed.
- CI: the selection job (`pathb-changes`) builds the tools that many legs share once when their caches miss (Path B's code
  generator, the mrbbc lowerer, the driver's compiled helpers, the native C emitter) and saves them. The legs, which start
  together, each built them on a miss: up to 50 runner-minutes of a run after a change to `tools/mrbbc`, `tools/pathb-cg`,
  bc2cpp or the runtime. Such a run starts its legs a few minutes later; a failed step there leaves the legs to build as before.
- CI: `tests/driver-mrbbc/run.sh` runs in the driver suites' leg of the `test` job alone (it also ran in the cases leg, on
  the same helpers from the same cache); `mrbc-rb (rest)` still runs it.
