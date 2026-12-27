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
- Equal strings of several files are one (sections with `SHF_MERGE` and `SHF_STRINGS`, of one-byte characters), unless `-O0` is given: a C++
  program of 40 files with `-g` is 3.7 MB rather than 6.9 MB, as GNU ld makes it. Debug strings stay as they are when one file has more
  than four fifths of them, as there is little to gain. A string that ends another one is not merged with it.
- Thin archives, and debug sections compressed with zlib (`Nfld::Inflate`, as mrbbc's runtime has no Zlib).

rustc (programs and cdylibs), Go's external linking with cgo, gcc's and clang's sanitizers, `-pg` and `--coverage` link with it.

## Options that builds use

- `--gc-sections`, `--print-gc-sections`: a section stays when the entry, `-u`, a name that other files can see, a constructor, a note
  or a retained section (`__attribute__((retain))`) reaches it through relocations. A function's `.eh_frame` record and its
  exception table live and go with it, a COMDAT group goes as a whole, and `__start_NAME` keeps every section `NAME`
  (`-z start-stop-gc`: it does not). Debug information does not keep anything; what it says about a dropped function becomes 0.
- `--version-script`: hidden names, versions with the ones they follow (`.gnu.version_d`), `.symver`'s `name@V` and `name@@V`. Patterns of
  C++ names as they are written (`extern "C++"`) are refused.
- `--dynamic-list`, `--export-dynamic-symbol`, `--exclude-libs`.
- `--wrap`, `--defsym` (a number, or a symbol and numbers added), `-z muldefs`, `--unresolved-symbols=ignore-all`,
  `--warn-unresolved-symbols` (such a name is 0).
- `--build-id`: the first bytes of a SHA-256 of the output, as many as the hash that was asked for has; also `uuid`, `0xHEX`.
- `--hash-style=sysv`, `gnu` and `both`; `-Map`; `-z stack-size`; `--sysroot`.
- TLS descriptors (`-mtls-dialect=gnu2`): direct in a program, kept in a shared library.

## One object of several: `-r`

`PartialLinker` reads the inputs as a program's (archive members too), then puts sections of the same name, type, flags and entry size one
after the other and keeps the relocations, with the symbols' new numbers. COMDAT groups stay groups with their sections apart, commons stay
commons, and strings are not merged, which the last link does. GNU ld, gold, lld and nfld link the result.

- An undefined thread-local symbol keeps its type: GNU ld refuses to match one without it.
- gcc names some groups with a local symbol in the group's own section; that symbol is written again so.
- `-s` drops debug information as `-S` does; the symbols stay. `.note.gnu.property` is dropped. An error: `--gc-sections`, `-Map`,
  `-shared`.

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

An error: linker scripts, other machines, debug sections compressed with zstd, LTO objects, relocations of read-only sections
(`-z notext`), objects of more than 65279 sections.

Accepted and ignored: `-O1` and up, `--compress-debug-sections` (the output is larger), `--icf=safe`. Equal constants (`.rodata.cst16`) and
strings of wide characters are not merged. A name that a shared library needs and no input has is not reported.

`gcc -fuse-ld=` takes a fixed list of names, so nfcxx's `NFCXX_LD` cannot select nfld with gcc as its linker driver.

## Speed

On a 4-core cloud machine, the linker alone, best of several runs. The large program is `mrbbc_lower` with `-g`: 134 MB of objects, 2.9
million relocations, 64 MB of output. Both are PIE.

| | large program | a small C++ program |
|---|---|---|
| mold 3.1.0 | 0.08 s | 0.013 s |
| mold 3.1.0, one thread | 0.10 s | 0.010 s |
| mold 2.40.4 | 0.10 s | 0.013 s |
| lld | 0.11 s | 0.019 s |
| lld, one thread | 0.16 s | 0.018 s |
| nfld, native | 0.12 s | 0.020 s |
| nfld, native, `--threads=1` | 0.25 s | 0.020 s |
| GNU ld | 0.41 s | 0.046 s |

The table is without `--build-id`, whose hash costs nfld another 0.02 s for the large program. Three things made it this fast (it was 0.48
s): the inputs are mapped into memory (`map_reads` in scripts/nfcxx-mrbbc.rb), a relocation's word is one store (WORD_STORE in
docs/notes/mrbbc-pathb.md), and the output is written by several processes.

## Several processes

mrbbc's threads are green ones, which take turns on one processor, so nfld forks (`write_with_others`). When every address is known, the
output is cut into slices of about 8 MB of work, where a relocation counts as 60 bytes. A large debug section is cut too, between two of its
relocations. Each process takes the number of the next slice from a pipe, makes the slice, applies its relocations and writes it into its
place of the file (`File.binwrite` with an offset). The first process writes the headers and the tables that nfld makes, then helps.

- The output does not depend on the number of processes: the slices do not, and the build ID is a hash of the slices' hashes, which the
  others send back through a pipe.
- When a process fails or finds an error, the first one writes everything again alone, so errors read as they do with one process.
- A split section whose relocations are not in the order of their places is written unsplit.
- An output with less than 8 MB of work is written by one process, as a fork costs about half a millisecond.
- `--threads=N`, `--thread-count=N` and `--no-threads` set the number; it is that of the processors the process may use, 16 at most.

What is left for one process is about 42 ms on the large program: 20 ms to read the inputs and resolve symbols, 12 ms to scan the
relocations of the code and data for what they need (GOT and PLT entries), 5 ms to merge strings. Splitting these between processes would
gain little: three forks cost 4 ms, and what a process finds (names, symbols) has to come back through a pipe and be put in the
one symbol table, which is most of the work. That needs threads that share memory.

Memory that the processes share (`Klass.shared` of `mrbbc-packed-struct.md`) does not change that. A scan by four processes that
wrote the relocations worth a look (89 000) into such an array, for the first process to act on in order, took 18 to 22 ms
where one process takes 12 to 13: the children alone took 14 to 16. As the slices' queue it could save about 1.4 µs a slice.

## Tests

`tests/nfld/run.sh` (with `options.sh`, the options above, beside it) links programs and shared libraries with nfld and the system's linker, in every combination of the two, and
compares what they print, and checks each refusal.

`tests/nfld/programs.sh` links programs that others wrote, by the native build when it is fresh: the code generator `tools/pathb-cg` (600 KB
of C++, whose output for its own tests must be that of the system-linked one, and whose functions and lines `addr2line` must find), Lua
with a C module, from an archive and from a shared library, and programs with sanitizers, coverage and `-pg`.

The `nfld` job of `.github/workflows/ci.yml` runs both on Ubuntu 24.04 with the native build and on 22.04 in Ruby, when the linker, its
tests, mrbbc or its runtime changes. There `NFLD_REQUIRE_NATIVE=1` and `NFLD_REQUIRE_TOOLS` turn what is missing into a failure.
