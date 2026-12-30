- mrbbc runtime: `Ractor.new { }`, `Ractor.value_of(r)`, `Ractor.make_shareable` and `Ractor.shareable?` on worker threads,
  in a runtime built with `-DMRBBC_THREADS=1` (8-byte values) and lowered with `--no-rt-direct --no-ic`
  (`docs/notes/mrbbc-ractor.md`). Each Ractor has its own heap, which its starter takes over with its value. 64 passes over a
  shared Array: 1.74 s on one Ractor, 0.29 s on eight.
