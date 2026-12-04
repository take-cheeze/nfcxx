- mrbbc's runtime on a target that is not hosted (the Wio Terminal's newlib) uses its own `sin`, `cos`, `atan2`, `hypot`
  and `pow` (`tests/mrbbc/runtime/mrbrt_crmath.c`): CORE-MATH's correctly rounded `sin`, `cos`, `atan2` and `hypot`, and
  glibc's own `pow` (Arm's optimized-routines, from musl) with the multiply-adds of glibc's x86-64 FMA build, all MIT
  licensed and ported to 32-bit integer arithmetic. newlib's differ from glibc's in the last bit on 3% to 18% of the
  inputs, so `Complex.polar`, `Complex#abs`, `Complex#arg`, `Float#**`, `Math.sin` and `Math.cos` printed other digits
  than mruby on x86-64; `complex_ops` and `complex_palette` now pass on the Wio, and `MRBBC_TARGET=wio` passes the whole
  lower suite. Hosted builds keep their libm (`-DMRBBC_CRMATH=0|1` overrides). The cost is about 15 KB of flash in every
  program (`pow`) and 41 KB in one that uses Complex. `tests/mrbbc/runtime/run.sh` runs `crmath_test.c`, which compares
  the functions with the host's libm over a million random doubles of each kind and checks their slow paths, and compares
  the Wio's results with the host's under qemu-system-arm.
