- Path B on arm64 hosts defines `__aarch64__` (and `__arm64__` on macOS), not `__x86_64__` and `__SSE2__`. On macOS a program that
  calls `stat` links now. `__ARM_NEON` is not defined: Path B has no `<arm_neon.h>`.
- Path B on arm64 Linux: plain `char` is unsigned, as in the ABI and with GCC. It was unsigned in constant expressions and signed at run
  time. `nfcxx` takes `-fsigned-char` and `-funsigned-char`, which it ignored with a warning.
- Path B on arm64 Linux: `va_arg(ap, long double)` moves on to the next argument (with `NFCXX_LONG_DOUBLE_ABI=aarch64`).
- Path B on arm64 Linux: `wchar_t` is `unsigned int`, as in the ABI and with GCC. It was `int`.
