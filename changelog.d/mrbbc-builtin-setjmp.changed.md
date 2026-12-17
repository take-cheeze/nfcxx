- mrbbc: `-DMRBBC_BUILTIN_SETJMP=1` (GCC) returns a raise to its protected region through `__builtin_setjmp`, whose buffer is
  five words where a hard-float Cortex-M4's `jmp_buf` is 160 bytes: the stack of every `mrbbc_protect` is 56 bytes smaller.
