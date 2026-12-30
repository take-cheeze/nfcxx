- mrbbc: `--thread-cells` keeps the inline caches of a program whose runtime has worker threads (`-DMRBBC_THREADS=1`): the
  cells of a site's cache are thread-local, and so is the runtime's state that the lowered code reads by name, in place of
  `--no-rt-direct --no-ic`. nfld built that way is as fast as before on one thread (4 to 6% slower on one of three links)
  where it was 1.6 to 2.2 times slower without inline caches. `threads: true` in `scripts/nfcxx-mrbbc.rb` builds a helper so
  (`docs/notes/mrbbc-ractor.md`).
- `scripts/parallel_map.rb` runs its block on the runtime's Ractors where the program has them, on forked processes
  otherwise.
