- Rust builds with `NFCXX_CACHE` or `--cache=DIR` reuse optimized SSA for unchanged functions after source edits. The cache log reports per-function hits and misses.
  On Linux, `scripts/mrustc-session.rb` can keep core, alloc and std metadata loaded between builds of a Rust 2021 program.
