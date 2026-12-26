- `tools/pathb-jit` compiles Path B's IL to machine code in process with Path B's own code generator and assembler, on x86-64, arm64 and riscv64 Linux and arm64 macOS.
  It replaces qbemir: `tools/qbe-mir` and the submodules `3rd/mir` and `3rd/sljit` are gone. The code runs 1.05 to 1.4 times as fast as sljit's, and large
  units compile in about the same time as with sljit where there are four processors, in 2.3 to 3.1 times that with one (`docs/notes/pathb-jit.md`, "Cost"). It also runs units with GNU vectors, which qbemir refused.
- nfceval's in-process route is `Engine::Route::jit`, `NFCEVAL_JIT=pathb` (`qbemir` still works there): the snippet's IL and code are cached, so a warm run starts no
  driver. It needs `scripts/pathb-jit.rb` in place of `scripts/setup-qbe-mir.sh`. `Route::qbemir`, `set_qbemir_lib`, `set_qbemir_opt` and the `NFCEVAL_QBEMIR_*` variables are
  gone: `set_jit_lib` and `NFCEVAL_JIT_LIB` name the library.
