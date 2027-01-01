`scripts/discourse-bench.rb` runs again on Ruby 4.0 under Bundler (it needed the `benchmark` gem), and has two new modes:
`dynamic` builds with the lowering's static paths off, and `world` builds with the flags the whole pinned Discourse world
is built with. The `clang` and `clang-lto` modes went with the host route through a C compiler.
