- nfceval (`lib/eval`) can run snippets in process through qbemir (opt-in: `Engine::set_route(Route::qbemir)` or
  `NFCEVAL_JIT=qbemir`): the driver writes the snippet's QBE IL (`NFCXX_PATHB_IL=1`, `pathb-ssa-build --il-only`) and
  the host compiles it with MIR; no assembler, linker, shared object or `dlopen` of the code. The IL and the machine code
  are cached, so a warm run starts no driver. Hosts `dlopen` the new `build/qbe-mir/libqbemir.so` (or link
  `libqbemir.a` with `-DNFCEVAL_QBEMIR_STATIC`). `tests/eval/run.sh` runs the host test on it (Path B), including an
  exception thrown by a bound host function through the snippet. `docs/notes/eval.md`.
