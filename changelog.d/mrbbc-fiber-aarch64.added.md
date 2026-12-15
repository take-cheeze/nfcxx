- mrbbc's Fibers switch stacks with a few AArch64 instructions on 64-bit Arm ELF targets (`MRBBC_FIBER_ASM` 3), as on
  x86-64 and Thumb-2. Android's bionic has no `swapcontext`, so its builds had no fibers before.
