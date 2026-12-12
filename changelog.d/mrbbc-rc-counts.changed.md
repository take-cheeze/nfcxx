- mrbbc: an opt-in reference-count verifier (`-DMRBBC_RC_VERIFY=1`, walking pool, 8-byte values) counts the heap references of
  Arrays, Hashes, object instance variables, closures, constants, globals, define_method bodies and (with `MRBBC_RC_ROOTS`) frame
  slots, and aborts when a counted object has fewer counts than references. `MRBBC_RC_FREE` frees unmarked objects whose count reaches
  zero. The lowerer's `--rc-counts` (set by bc2cpp when the runtime is built with the verifier) counts register and frame stores.
  `tests/mrbbc/runtime/rc_test.c`, `tests/bc2cpp/mrbbc_hash_map.rb`.
