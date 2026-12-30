- mrbbc runtime: `ThreadRactor.new { }`, `ThreadRactor.value_of(r)`, `ThreadRactor.make_shareable` and `ThreadRactor.shareable?`: blocks on
  worker threads that share the starter's objects (`Ractor` stays a forked process each),
  in a runtime built with `-DMRBBC_THREADS=1` (8-byte values) and lowered with `--no-rt-direct --no-ic`
  (`docs/notes/mrbbc-thread-ractor.md`). Each one has its own heap, which its starter takes over with its value. 64 passes over a
  shared Array: 1.74 s on one, 0.29 s on eight.
