- `tools/qbe-as` assembles arm64 Linux objects too, equal to GNU as's (`--arch=arm64`): `NFCXX_PATHB_AS=qbe-as` takes QBE's `arm64`
  target, and qbemir assembles inline asm in process on aarch64.
- qbe-as puts local commons behind everything else in `.bss`, as GNU as does.
