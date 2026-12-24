- Path B: variable-length arrays in more than one thread. EDG's runtime keeps them in one pool without a lock, so any threaded program with
  them could crash or get another thread's memory. `be/nfcxx_vla.c` has a pool for each thread, freed when the thread ends; the
  AddressSanitizer one is freed too (`tests/pathb-omp/vlathreads.c`).
