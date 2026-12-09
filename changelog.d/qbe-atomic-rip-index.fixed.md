- Path B with `-fPIC` or `-fdata-sections`: an atomic add or compare-exchange on an element of a global array with a
  run-time index (`std::atomic<T> a[N]; a[i].fetch_add(1)`) no longer fails to assemble ("not a valid base/index
  expression": QBE wrote `a(%rip, %reg, 8)`). Before, the default backend then built that unit with gcc instead.
  3rd/qbe `test/atomic_index.ssa`, `tests/cxx-driver/run.sh`.
