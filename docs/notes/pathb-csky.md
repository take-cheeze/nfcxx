# C-SKY CK803 (`--target=csky`)

`nfcxx --target=csky` and `nfcc --target=csky` compile C and C++ for bare-metal CK803 (ABI v2, little endian, soft
float) through Path B and QBE's csky target, against csky-elf-gcc's newlib and libstdc++. Objects call and are called by
gcc's. The toolchain is found through `CSKY_PREFIX` (default `csky-elf-`); `scripts/setup-pathb.sh` must see it, to
write the front end's predefined macros (`lib_linux_csky`).

The front end is EDG's `linux_csky` target configuration (3rd/edg): ILP32, plain `char` unsigned, `wchar_t` is `long`,
`long double` is `double`, `long long` and `double` aligned on 4.

The driver takes `-c`, `-o`, `-I -D -U -include -isystem -std= -g` and, when linking, what csky-elf-g++ takes (objects,
`-T`, `-nostartfiles`, `-l`, `-L`, `-Wl,`). It adds `libnfcxxcsky.a` (`lib/csky`). Startup code, the linker script and
system calls are the program's.

## Atomics

CK803 has no atomic instructions and the toolchain no libatomic. `lib/csky/atomic.c` provides `__atomic_*` and
`__sync_*` by masking interrupts (`PSR.IE` and `FE`): one core only, supervisor mode, no protection from DMA or an NMI.
Define `nfcxx_atomic_lock` and `nfcxx_atomic_unlock` to lock differently.

## Limits

- A misaligned access faults: packed structure members that are not naturally aligned are not handled.
- No `__builtin_return_address` or `__builtin_frame_address`, no inline assembly, no `_Float16`, `__int128`, TLS
  through `__thread` needs libgcc's emulated TLS, no `--asan`, `--safe-pointers` or `--profile`.
- Code that sizes a type by `long` for 8 bytes is wrong here.

## Tests

`tests/csky/run.sh` builds tests/cases and tests/c with nfcxx and with csky-elf-g++ and runs both on XuanTie's
qemu-cskyv2 (user mode: `CSKY_QEMU`).
