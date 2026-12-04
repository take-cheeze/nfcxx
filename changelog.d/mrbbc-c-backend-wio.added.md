- mrbbc has a C backend: `scripts/pathb-c-emit.rb` turns the lowering's Path B IR into C99 (memcpy loads and stores, no
  strict-aliasing or signed-overflow assumptions, the runtime's own prototypes from `mrbrt.h`), so any C compiler builds a
  lowered program, including the 32-bit Arm compilers QBE has no target for. `mrbbc_lower --pointer=4` lowers for ILP32
  (64-bit value words become `long_long`; the IR's `(layout ...)` header says which, and the C checks it at compile time).
  `tests/mrbbc/lower/run.sh` takes `MRBBC_BACKEND=c`, `MRBBC_TARGET=armhf` (Thumb-2 under qemu-arm) and `MRBBC_TARGET=wio`
  (the Wio Terminal's Cortex-M4F on qemu-system-arm's mps2-an386 with semihosting, in the Wio's 512 KiB flash and 192 KiB
  SRAM). New `tests/mrbbc/wio/build.sh` turns a `.rb` into objects for an Arduino or PlatformIO Wio project (and a test
  ELF); Onigmo is cross-built for arm-none-eabi without its Unicode property tables to fit the flash. On a non-hosted
  target the collector's threshold is max(live / 2, 32 KiB) (`-DMRBBC_GC_MIN_THRESHOLD`, `-DMRBBC_GC_GROWTH_PERCENT`); an
  object allocation that finds no memory collects and retries, and fiber stacks count towards the next collection.
