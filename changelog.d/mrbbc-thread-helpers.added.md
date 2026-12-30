- `threads: true` in `scripts/nfcxx-mrbbc.rb` builds a compiled helper on the runtime with worker threads (Linux, 8-byte
  values), lowered with `--thread-state`. `scripts/parallel_map.rb` runs its block on `ThreadRactor`s where the program
  has them, on forked processes otherwise. The cells of a simple `new`'s cache are each thread's own too.
