- nfcast JIT (`lib/ast/nfcast_jit.cpp`): `NFCAST_JIT_PERF=map` writes `/tmp/perf-<pid>.map` and `NFCAST_JIT_PERF=dump` writes a
  perf jitdump (`jit-<pid>.dump`, with the code bytes) for every loop it maps, named `nfcast_jit:<chunk>:<line>:<kind>`, so
  `perf report` names the loops and `perf inject --jit` plus `perf annotate` profile them per instruction (docs/notes/ast.md, "JIT").
