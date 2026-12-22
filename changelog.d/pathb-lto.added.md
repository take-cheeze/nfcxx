- Path B: `-flto` (nfcc and nfcxx, x86-64 Linux) is link-time optimization. A compile stores the unit's IR in a section of its
  object, which stays a complete object, and a link with `-flto` merges the IR of those objects into one module
  (`scripts/pathb-lto-merge.rb`) and compiles it again, so the inliner works across translation units. It was accepted and
  ignored before. `-fno-lto` undoes it; `NFCXX_LTO_VERBOSE=1` reports what was merged. `docs/notes/pathb-lto.md`,
  `tests/lto/run.sh`.
