- mrbbc fibers no longer need `mmap`: a fiber's stack is allocated with `malloc` and guarded by a canary checked at each
  switch (`-DMRBBC_FIBER_GUARD_PAGE=1` keeps the mmap'd guard page on POSIX hosts), and a Thumb-2 context switch (saving
  s16-s31 with a hardware FPU) runs fibers on Cortex-M microcontrollers such as the Wio Terminal without `ucontext`.
  `Process.clock_gettime` raises NotImplementedError where newlib has no POSIX clocks, so `mrbrt.c` builds for bare-metal
  Cortex-M. New `tests/mrbbc/runtime/fiber_test.c` and `fiber_arm.sh` (qemu-arm), run in CI.
