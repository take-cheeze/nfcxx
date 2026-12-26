# nfld: a linker in Ruby

`scripts/nfld.rb` links x86-64 ELF programs (dynamic or static, position-independent or not) and shared libraries. It takes the
command line that gcc and clang give `ld`:

```
g++ -B scripts/nfld-bin main.o other.o -o prog
g++ -B scripts/nfld-bin -shared part.o -o libpart.so
```

`-B` makes the compiler driver run `scripts/nfld-bin/ld`, which runs the native build of the linker when it is fresh and Ruby
otherwise (`NFCXX_NFLD_BACKEND=ruby` or `mrbbc` picks one). The native build:
`bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld`. Both write the same bytes.

## What it links

Programs against glibc, libstdc++ and libgcc, by `-pie`, `-no-pie`, `-static` and `-static-pie`, and shared libraries: exceptions,
threads, iostreams, thread-local variables, IFUNCs, `dlopen`.

- Inputs: object files, archives (their index; a member is read when it defines a name that is needed), `GROUP`/`INPUT` scripts
  (what `libm.a` is), `-l`, `-L`, `--whole-archive`, `-u`, `-e`, `@file`.
- Strong, weak, common and undefined weak symbols, COMDAT groups, `__start_`/`__stop_` symbols and the linker's own (`_end`, ...).
- `.init_array` by priority; `.eh_frame` without the records of dropped functions, and `.eh_frame_hdr` when asked for.
- A GOT only where one is needed: `GOTPCRELX` loads and calls and `GOTTPOFF` loads become direct ones. The other thread-local
  models (`TLSGD`, `TLSLD`) become local-exec in a program, or initial-exec for a library's variable; a shared library keeps them.
- IFUNCs through a PLT entry each and `IRELATIVE` relocations, in a static program between `__rela_iplt_start` and `__rela_iplt_end`.
- Read-only, code and data segments, RELRO, a symbol table, debug information as it comes; `-s`, `-S`.

## Dynamic linking

- `-lNAME` finds `libNAME.so` before `libNAME.a`, but for `-Bstatic`; `--as-needed`, `--push-state`; `-soname`, `-rpath`,
  `-Bsymbolic`, `--export-dynamic`, `-z defs`.
- A program gives a library its own definition of a name that the library uses or defines, and only those names, unless
  `--export-dynamic`. In a shared library every visible name can be replaced so.
- A program compiled for a fixed address that uses a library's data gets a copy of it (`R_X86_64_COPY`), under each name that the
  library has for that address. A function whose address it uses has that address in its PLT entry, for the libraries too; the
  entry then has a slot of its own, filled by a `JUMP_SLOT` relocation, whose lookup passes over the entry itself.
- The versions of the libraries' symbols (`.gnu.version_r`), `.gnu.hash`.
- Always `-z now`: every function is found at the start, through `GLOB_DAT` relocations of the GOT, which is then read-only.
  `-z lazy` is taken and has no effect, so a library whose missing function is never called does not load.

## What it does not do

An error: `-r`, linker, version and dynamic list scripts (a library's own symbols have no versions), `--exclude-libs`, `--defsym`,
`--wrap`, other machines, compressed debug sections, LTO objects, `TLSDESC`, relocations of read-only sections (`-z notext`).

Accepted and ignored: `--gc-sections` (the output is larger), `--build-id`, `-O`, `--hash-style` (always `gnu`),
`--compress-debug-sections`. Equal strings are not merged. A name that a shared library needs and no input has is not reported.

`gcc -fuse-ld=` takes a fixed list of names, so nfcxx's `NFCXX_LD` cannot select nfld with gcc as its linker driver.

## Speed

On a 4-core cloud machine, the linker alone, best of several runs (nfld uses one thread and keeps the output in memory). The large
program is `mrbbc_lower` with `-g`: 134 MB of objects, 2.9 million relocations, 64 MB of output. Both are PIE.

| | large program | a small C++ program |
|---|---|---|
| mold 3.1.0 | 0.09 s | 0.015 s |
| mold 3.1.0, one thread | 0.10 s | 0.010 s |
| mold 2.40.4 | 0.10 s | 0.016 s |
| lld | 0.12 s | 0.019 s |
| lld, one thread | 0.16 s | 0.017 s |
| GNU ld | 0.38 s | 0.045 s |
| nfld, native | 0.48 s | 0.031 s |
| nfld, Ruby 3.3 | 2.13 s | 0.13 s |

One thread of mold is five times as fast as nfld on the large program, so threads are not what nfld lacks first. Of its time about
half is applying relocations, 95% of which are debug information's `R_X86_64_64` and `R_X86_64_32`, and a quarter is reading the
inputs into Strings of its own (mold and lld map the files). A relocation's bytes are stored one at a time (`Linker#put32`,
`put64`), each with the tests of `String#setbyte`.

## Next

Storing a word at once (`out[at, 8] = [v].pack("Q<")` as one store in mrbbc), mapping the inputs, applying relocations in parallel,
`--gc-sections`, merging of strings, version scripts.

`tests/nfld/run.sh` links programs and shared libraries with nfld and the system's linker, in every combination of the two, and
compares what they print, and checks each refusal.
