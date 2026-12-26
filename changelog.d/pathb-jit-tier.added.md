- `tools/pathb-jit`: `pathb_jit_tier` compiles a hot function again, with the small functions of its unit inlined and a test for the one callee that the profile saw at
  a call through a pointer (`pathb-jit --profile N --tier SIZE`). `kfib(32)` takes 5.0 ms in the place of 8.8, and a loop of calls through a pointer 26 ms in the place
  of 62 (`docs/notes/pathb-jit.md`, "A hot function again").
