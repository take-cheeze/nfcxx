- qbemir, the JIT behind `NFCEVAL_JIT=qbemir` and `qbemir-run`, runs on macOS on Apple silicon: both tiers, exceptions, the code cache
  and inline asm (`scripts/setup-qbe-mir.sh`). `lib/eval`'s shared objects also link there when a snippet calls the host.
