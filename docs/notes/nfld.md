# nfld: a linker in Ruby

`scripts/nfld.rb` links static x86-64 ELF executables. It takes the command line that gcc and clang give `ld`:

```
g++ -B scripts/nfld-bin -static main.o other.o -o prog
```

`-B` makes the compiler driver run `scripts/nfld-bin/ld`, which runs the native build of the linker when it is fresh and Ruby
otherwise (`NFCXX_NFLD_BACKEND=ruby` or `mrbbc` picks one). The native build:
`bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld`. Both write the same bytes.

## What it links

Programs against the static glibc, libstdc++ and libgcc: exceptions, threads, iostreams, thread-local variables, IFUNCs.

- Inputs: object files, archives (their index; a member is read when it defines a name that is needed), `GROUP`/`INPUT` scripts
  (what `libm.a` is), `-l`, `-L`, `--whole-archive`, `-u`, `-e`, `@file`.
- Strong, weak, common and undefined weak symbols, COMDAT groups, `__start_`/`__stop_` symbols and the linker's own (`_end`, ...).
- `.init_array` by priority; `.eh_frame` without the records of dropped functions, and `.eh_frame_hdr` when asked for.
- A GOT only where one is needed: `GOTPCRELX` loads and calls and `GOTTPOFF` loads become direct ones. The other thread-local
  models (`TLSGD`, `TLSLD`) become local-exec.
- IFUNCs through a PLT entry each and `IRELATIVE` relocations between `__rela_iplt_start` and `__rela_iplt_end`.
- Read-only, code and data segments, RELRO, a symbol table, debug information as it comes; `-s`, `-S`.

## What it does not do

An error: shared libraries (as input or output), `-pie`, `-r`, linker scripts, other machines, compressed debug sections, LTO
objects. Accepted and ignored: `--gc-sections` (the output is larger), `--build-id`, `-O`, `--hash-style`. Equal strings are not
merged. `gcc -fuse-ld=` takes a fixed list of names, so nfcxx's `NFCXX_LD` cannot select nfld with gcc as its linker driver.

## Speed

On a 4-core cloud machine, best of the runs made (one thread; whole output in memory):

| | GNU ld | nfld, native | nfld, Ruby 3.3 |
|---|---|---|---|
| a C++ program with `-g` (5 MB output) | 0.10 s | 0.14 s | 0.36 s |
| `mrbbc_lower` with `-g` (134 MB of objects) | 0.53 s | 1.25 s | 2.8 s |

The GNU ld times include the compiler driver, and lld takes 0.06 s for the first. Nearly all of nfld's time is applying relocations, a word at a time
(`Linker#relocate`); most of them are debug information's.

## Next

Position-independent executables and dynamic linking (`.dynsym`, `.gnu.hash`, `.rela.dyn`, copy relocations, symbol versions),
`--gc-sections`, merging of strings, applying relocations in parallel.

`tests/nfld/run.sh` links programs with nfld and the system's linker and compares what they print, and checks each refusal.
