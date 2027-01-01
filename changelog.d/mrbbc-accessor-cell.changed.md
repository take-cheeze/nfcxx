- mrbbc: with `--thread-state` the inlined sites of one accessor share a cache cell (ACCESSOR_CELL,
  `--no-accessor-cell`), so a new thread has less state to clear: nfld's went from 3.35 MB to 1.36 MB, and its debug
  link from 66 to 63 ms. nfld's relocation routines read an Array's small Integers without a call
  (`mrbbc_int_read_here`).
