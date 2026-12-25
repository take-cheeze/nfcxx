- qbemir: on-stack replacement from the sljit tier into MIR's code (`QBEMIR_OSR=1`, `qbemir_osr`; off by default).
  When a loop's count runs out, the running frame calls the function's continuation at that block, which MIR makes
  then from the function's IL (`tools/qbe-mir/qbecont.c`: the live temporaries by QBE's `filllive`, no stack map),
  and returns its result, so a function called once with a long loop reaches MIR's speed in that call: `kdot`,
  `kmatmul` and `kcollatz` called once take 127.5, 108.0 and 339.5 million instructions against 249.8, 196.3 and 482.0
  tiered without it (MIR `-O2` alone: 131.1, 109.7, 343.5). `qbecont_exit` makes a guard's failing edge of a
  specialized copy a call of the generic continuation (mid-function exits; `# qbemir-cont` and `# qbemir-exit` lines
  drive it from IL text). `qbemir_osr_stats`, `qbemir-run --time`, `tests/qbe-mir/osr.sh`. docs/notes/qbe-mir.md,
  "Tiering".
