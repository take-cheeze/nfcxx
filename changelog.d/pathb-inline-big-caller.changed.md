- Path B inliner: a caller over 6000 IR nodes takes only tiny callees and those that must be inlined (`pathb-ir-opt.rb
  --big-caller`, `NFCXX_INLINE_BIG_CALLER`, 0 for no rule). The back end allocates registers a function at a time, and
  a very large function got slower with each body copied into it: Lua's `luaV_execute` is a third smaller and `fib` runs
  26% faster, SQLite's workload 10% faster with 4% less code, and `sqlite3.c` compiles in 40 s (51 to 56 s).
