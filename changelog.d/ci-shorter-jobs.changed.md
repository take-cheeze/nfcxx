- CI's longest jobs do less work for the same tests. `tests/pathb-borrow/run.sh` checks its files in one part for each
  processor; the RISC-V programs of `tests/pathb-jit/host.sh` link without relaxation; `mrbbc_lower` is built at `-O1`, which
  takes less than half the time and lowers as fast, is shared by the jobs through one cache entry that is saved as soon as it is
  built (`.github/actions/mrbbc-lower`), and is not compiled again by the lowering suites; the native tests of the
  `mrbc-rb` job start in the order of their measured times, and the closed world prelude's programs, which took 47 of its 53
  minutes, have a leg of their own.
