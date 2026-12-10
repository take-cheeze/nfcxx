- nfcpoly (`lib/poly`): `nfcpoly::bind_sys(ctx)` gives scripts of every language raw Linux system calls (`syscall`,
  `syscall_nr`), constants and structure layouts of the target's headers (`sys_const`, `sys_sizeof`, `sys_offsetof`; tables generated
  by `scripts/gen-poly-linux-sys.rb` for x86_64, aarch64 and riscv64), native library calls (`native_call`; `win32_call` on Windows)
  and native memory (`Mem`). Opt-in: without the call a script has none of it. `tests/poly/sys.cpp`, `tests/poly/linux-sys-check.sh`,
  `tests/poly/win32.sh` (MinGW-w64 and Wine).
  On Windows, `win32(name, ...)`, `win32_const` and `win32_fn` use a table generated from Microsoft's Win32 metadata
  (`scripts/setup-poly-win32meta.sh`, checked against MinGW-w64 by `tests/poly/win32meta-check.sh`).
