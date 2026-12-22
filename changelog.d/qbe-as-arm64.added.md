- `tools/qbe-as` assembles arm64 Linux objects too, equal to GNU as's (`--arch=arm64`): `NFCXX_PATHB_AS=qbe-as` takes QBE's `arm64`
  target, and qbemir assembles inline asm in process on aarch64.
- `tools/qbe-as` assembles i386 Linux objects (`--arch=i386`): `NFCXX_PATHB_AS=qbe-as` takes Path B's `--i386`, but not `--m16`.
- qbe-as puts local commons behind everything else in `.bss`, as GNU as does.
- `tools/qbe-as` assembles riscv64 Linux objects (`--arch=riscv64`), equal to those of `as -mno-relax`: `NFCXX_PATHB_AS=qbe-as` takes QBE's
  `rv64` target, and qbemir assembles inline asm in process on riscv64.
