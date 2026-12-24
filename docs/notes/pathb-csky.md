# C-SKY CK803 (`--target=csky`)

`nfcxx --target=csky` and `nfcc --target=csky` compile C and C++ for bare-metal CK803 (ABI v2, little endian, soft
float) through Path B and its code generator `tools/pathb-cg` ([pathb-cg.md](pathb-cg.md); `NFCXX_PATHB_CODEGEN=qbe` is QBE's csky target), against csky-elf-gcc's newlib and libstdc++. Objects call and are called by
gcc's. The toolchain is found through `CSKY_PREFIX` (default `csky-elf-`); `scripts/setup-pathb.sh` must see it, to
write the front end's predefined macros (`lib_linux_csky`).

## Obtaining the toolchain

The C-SKY toolchain is T-Head's (Xuantie) `csky-elfabiv2` GCC for CK803. It is not packaged by most distributions;
download a prebuilt binary from the community mirror
[crosstyan/Xuantie-800-gcc-elf-newlib-prebuilt](https://github.com/crosstyan/Xuantie-800-gcc-elf-newlib-prebuilt)
(release `v0.1.1`, asset `Xuantie-800-gcc-elf-newlib-x86_64.tar.xz`) or from T-Head's own developer portal, extract
it and point `CSKY_PREFIX` at its `bin/csky-elf-`:

```sh
tar -xf Xuantie-800-gcc-elf-newlib-x86_64.tar.xz
export CSKY_PREFIX=/path/to/extracted/bin/csky-elf-
```

Its binutils need `libfl.so.2` (Debian and Ubuntu: `libfl2`).

`scripts/setup-pathb.sh` picks it up automatically once `csky-elf-g++` is on `PATH` (via `CSKY_PREFIX`), and writes
`lib_linux_csky/predefined_macros.txt`. Without the toolchain the front end builds but the C-SKY target's predefined
macros are missing, so `tests/csky/run.sh` cannot run.

The front end is EDG's `linux_csky` target configuration (3rd/edg): ILP32, plain `char` unsigned, `wchar_t` is `long`,
`long double` is `double`, `long long` and `double` aligned on 4.

The driver takes `-c`, `-o`, `-I -D -U -include -isystem -std= -g` and, when linking, what csky-elf-g++ takes (objects,
`-T`, `-nostartfiles`, `-l`, `-L`, `-Wl,`). It adds `libnfcxxcsky.a` (`lib/csky`). Startup code, the linker script and
system calls are the program's. `-flto`, `-flto=thin` and `-fno-fat-lto-objects` optimize at the link
(`docs/notes/pathb-lto.md`, "C-SKY").

## DSP and FPU

The default is soft float and no DSP. `-mcpu=ck803e` (DSP), `ck803f` (FPU) and `ck803ef` (both) select a CPU, as with
csky-elf-gcc. `-mfloat-abi=softfp` with an `f` CPU computes `float` `+ - * /`, comparisons and conversions to and from
32 bit integers on the FPU; calls still pass floats in general registers, so objects link with soft-float ones. `double`,
64 bit conversions, `sqrtf` and `-mfloat-abi=hard` are not covered. The FPU flushes denormals to zero on qemu's CK803
unless `FCR` says otherwise, and interrupt handlers that save no FPU registers must not use floats.

DSP instructions are reached through inline assembly only: neither compiler has builtins for them, and Path B does not
generate them. The front end does not know `hi`, `lo` or `vr0` as clobbers. The toolchain's libraries carry no DSP
attribute, so GNU ld needs `-Wl,--no-warn-mismatch` for `ck803e` and `ck803ef` (the driver passes it).

## The assembler

Objects are assembled by `tools/csky-as` (built on first use by `scripts/csky-as.rb`), which writes what
`csky-elf-as` writes for the same `-mcpu`, except for the producer string of the `.debug_info` it adds to a `-g` object and
for `subi sp, n` above 508, which GNU as 2.47 encodes wrongly. It covers CK803's integer, DSP and FPUv2 instructions, the data,
section and symbol directives, `.macro`/`.rept`, `.cfi_*` and `.loc`; no coprocessor or cache
instructions, `@GOT`-style suffixes or `.if`. `NFCXX_CSKY_AS=gas` (or another command) assembles with that instead.
The toolchain still links.

`scripts/csky-as-check.rb FILE.s...` compares the two assemblers' objects; `scripts/csky-as-fuzz.rb DIR` writes
random sources for it.

## Atomics

CK803 has no atomic instructions and the toolchain no libatomic. `lib/csky/atomic.c` provides `__atomic_*` and
`__sync_*` by masking interrupts (`PSR.IE` and `FE`): one core only, supervisor mode, no protection from DMA or an NMI.
Define `nfcxx_atomic_lock` and `nfcxx_atomic_unlock` to lock differently.

## Limits

- A misaligned access faults: packed structure members that are not naturally aligned are not handled.
- No `__builtin_return_address` or `__builtin_frame_address`, no register clobbers in inline assembly, no `_Float16`, `__int128`, TLS
  through `__thread` needs libgcc's emulated TLS, no `--asan`, `--safe-pointers` or `--profile`.
- Code that sizes a type by `long` for 8 bytes is wrong here.

## Tests

`tests/csky/run.sh` builds tests/cases and tests/c with nfcxx and with csky-elf-g++ and runs both on XuanTie's
qemu-cskyv2 (user mode: `CSKY_QEMU`). Without the emulator or the toolchain it is skipped, or fails when `CSKY_REQUIRED` is
set, as in CI. The emulator is XuanTie's fork of QEMU, built in about a minute (it needs glib and Python's `distlib`):

```sh
git clone --depth 1 https://github.com/XUANTIE-RV/qemu && mkdir qemu/build && cd qemu/build
../configure --target-list=cskyv2-linux-user --disable-docs --disable-tools --disable-system --disable-werror
ninja qemu-cskyv2 && export CSKY_QEMU=$PWD/qemu-cskyv2
```

The prebuilt toolchain above is configured with `--enable-sjlj-exceptions`: its libraries have no `_Unwind_Resume` and no
`__gxx_personality_v0`, which the code of nfcxx for a C++ function with a cleanup or a handler calls. A program that needs them
does not link with it, and the suite counts it as `no-eh` (13 cases), not as passed.
