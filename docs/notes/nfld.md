# nfld: a linker in Ruby

`scripts/nfld.rb` links ELF programs (dynamic or static, position-independent or not) and shared libraries for x86-64, AArch64 and riscv64, and
programs, dynamic libraries and bundles for macOS on arm64. It takes the command line that gcc and clang give `ld`:

```
g++ -B scripts/nfld-bin main.o other.o -o prog
g++ -B scripts/nfld-bin -shared part.o -o libpart.so
```

`-B` makes the compiler driver run `scripts/nfld-bin/ld`, which runs the native build of the linker when it is fresh and Ruby
otherwise (`NFCXX_NFLD_BACKEND=ruby` or `mrbbc` picks one). The native build:
`bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld`. Both write the same bytes.

`scripts/nfld-or-ld` in place of `scripts/nfld-bin` runs the system's linker for what nfld does not do (below), which it says with exit
status 3; an error in the program is an error, with status 1. `NFLD_FALLBACK_LOG=FILE` gets a line with the reason for each such link.
`NFCXX_LD=nfld` and `-fuse-ld=nfld` give the compiler this directory, in nfcxx and in the Rust route (`scripts/mrustc-monomir.sh`): gcc's
own `-fuse-ld=` takes a fixed list of names.

## The default linker

A link by `nfcc` or `nfcxx` that names no linker is nfld's (`scripts/nfcxx-default-ld.rb`). The drivers put
`scripts/nfld-default` first in `COMPILER_PATH`, where the host compiler (gcc, clang) looks for its `ld` before its own
directories. That `ld` runs nfld's native build. The system's linker makes the link instead when

- the native build is missing or stale (the linker in Ruby takes a tenth of a second to start, which a default must not
  cost: `scripts/setup-mrbbc-scripts.rb --all` builds it with the driver's helpers), or
- nfld says the link is not one it does (exit status 3, below), or
- the compiler only asks which linker it has (`--version`, `-v`, `--help`).

`NFLD_FALLBACK_LOG=FILE` gets a line for each such link, with the reason.

| | |
|---|---|
| nothing | nfld's native build, else the system's linker |
| `-fuse-ld=system`, `NFCXX_LD=system` | the host compiler's own linker, as before nfld was the default |
| `-fuse-ld=nfld`, `NFCXX_LD=nfld` | nfld with either build (`scripts/nfld-or-ld`: in Ruby when the native build is not fresh) |
| `-fuse-ld=NAME`, `NFCXX_LD=NAME` | `ld.NAME` (the host compiler does not find one in `scripts/nfld-default`) |
| `-B DIR` with an `ld` | that one: `-B` is read before `COMPILER_PATH` |

The last `-fuse-ld=` of a command decides, and the command before `NFCXX_LD`. The choice is `NFCXX_LD` for a driver that
the driver starts. A compiler that is given its linker another way keeps it: one built with `--with-ld`, or a wrapper that
passes its own `-B` (nixpkgs' cc-wrapper).

The three `ld` programs (`scripts/nfld-bin`, `scripts/nfld-or-ld`, `scripts/nfld-default`) are one bash each over
`scripts/nfld-launch.sh` and start nothing but the linker; the launcher is about 3 ms of a link. With it, the linker
alone (medians of 31 alternating runs, x86-64, gcc 15, GNU ld 2.46):

| | nfld by default | the system's linker |
|---|---|---|
| a C program of one object, the linker | 10.5 ms | 8.0 ms |
| a C++ program of one object, the linker | 14.2 ms | 26.3 ms |
| `nfcc main.o -o main` | 57 ms | 60 ms |
| `nfcxx main.o -o main` | 63 ms | 72 ms |
| `nfcc sqlite3.o main.o -o sqlite` | 64 ms | 70 ms |

nfld's messages are its own: `undefined symbol NAME` and `duplicate symbol NAME` where GNU ld says `undefined reference to`
and `multiple definition of`.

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
  than four fifths of them, as there is little to gain. A string that ends another one is not merged with it. Strings of wide characters
  and constants (`.rodata.cst16`) are merged the same way.
  From a megabyte of strings on, several processes look at them: this one merges the first files' and the others send back, for
  the rest, each string's place and the strings that had none yet (files of one program share most of theirs), which are added
  in the order of the files, so the output is the one a single process writes. That took a debug link of 41 C++ files from 289
  to 234 ms.
- Writing: a slice's sections are joined into a String of the size they need and relocated there (one that grows is moved and
  ends with room for twice as much). Debug information's references to functions that went with their groups, which are more
  than a third of a C++ program's relocations, are answered from the table of addresses like the others (`DROPPED`). Together
  that took the write of the same link from 719 to 511 ms of processor time.
  An x86-64 relocation's three words are read from the table where they are (`relocate_words`; WORD_LOAD), not from an
  Array of a piece's words: the same link went from 224 to 206 ms and a large one without debug information from 122 to 108.
  CRuby keeps the Array (`IN_PLACE`), which is quicker there.
  The three are one assignment, `off, info, addend = data.byteslice(at, 24).unpack("q<q<q<")`, which the compiler reads with
  one test of the place (WORD_LOADS): about 1 ms of a debug link's 87.
  The plain ones are applied by a function of `scripts/nfld-codec.c` (`NfldCodec.relocs`): R_X86_64_64 and R_X86_64_32 against
  a symbol whose address the object's table of addresses has, and the 32-bit ones against the merged strings' section symbol
  that the loop found last, which are all of what debug information has but each symbol's first. It goes on from a place in
  the table and answers where it stopped: at a relocation of another kind, a symbol with no address yet, a value that does
  not fit, a place before the last one of a part that is to be in order. `relocate_words` does that one itself, as before,
  and asks again; where a call applied none (a section of code has few plain ones) it asks less and less often, down to once
  in 64 relocations. The loop was about 190 instructions a relocation and a third of the write: the debug link went from 88
  to 80 ms (the write from 37 to 29) and the PIE link from 61 to 57, with the same output.
- Reading: an object's section headers, symbol table and COMDAT groups, and a shared library's symbols, are read where
  they are in the file too (`SYMBOLS_IN_PLACE`), not unpacked into Arrays: a C++ object with debug information has more
  sections than symbols, and most of its groups are dropped. The read of a 46-object debug link went from 33 to 27 ms.
  RISC-V objects keep the Array of symbols, as their relocations name nearly every symbol and relaxation changes the
  table. CRuby keeps the Arrays.
- A shared library's names are not listed when it is read. libstdc++, libm, libc and the others of a C++ link define
  10,500 names, of which the link's 1,300 global symbols use a few hundred; a String for each, and an entry for each in
  a Hash of the linker's, were a quarter of the time of reading the files. A name is now looked up in the library's own
  table, `DT_GNU_HASH`, as the loader does (`SharedFile#find`, `NfldCodec.dso_find`): when a global symbol is made
  (`Linker#global`, one call for all the libraries read so far, in their order: `definer`), for the undefined ones when a
  library is read (`add_library`), and for `wanted?`. Only the names that a library leaves undefined are listed, which
  that table puts before the others (`NfldCodec.dso_split` checks that the library is so). The names with a version that
  is not the default one (`name@VERSION`), those at an address (a copy relocation's aliases, `names_at`:
  `NfldCodec.dso_at` looks through the symbols) and all of them for `-y`, or when a library needs a name that nothing
  has (`check_libraries`), are made when they are asked for. A library without the table (`--hash-style=sysv`), and every library under CRuby,
  has its names listed and looked up in a Hash of its own (`list`, `find_listed`); `tests/nfld/options.sh` has both, and
  each link that the native build and Ruby are compared on has the two ways. Processor time of the stages, medians of
  30 alternating runs: the debug link's read from 19.6 to 15.7 ms and its scan from 4.1 to 2.6 ms (the Hash of a
  library's names by address is not made either), the PIE link's read from 11.6 to 7.6 ms and its scan from 8.3 to
  6.9 ms.
- The names of the global symbols and of the COMDAT groups that the objects have are kept in two tables of
  `scripts/nfld-codec.c` (`NfldCodec.names_find`, `names_add`), beside `@globals`. The 46 objects of the debug link name
  13,000 global symbols, 1,300 different ones, and as many groups, nearly all of which an earlier object had: each name
  was made a String and looked up in a Hash. A name is now looked up where it is in the file, and the symbol that the
  table's number stands for is taken from an Array (`@met_symbols`); a name that is new goes the old way, through
  `Linker#global`, and into the table. Not for a name with a version (`name@VERSION` is one symbol where it is defined
  and another where it is not), nor with `--wrap` or `-y`, which look at each name. CRuby keeps the Hashes. The debug
  link's read went from 13.4 to 11.5 ms of processor time (30 alternating runs, three times over; its scan takes 0.5 ms
  more, the symbols being met there first); the PIE link's, 8 objects, is as it was. The table's hash is not
  `strs_hash` of the merged strings, nor the same instructions: the compiler made one function of the two, out of the
  loop over a section's strings that it was part of, and the merge was 10% slower.
- The mapped inputs' pages come as they are read. The runtime mapped a file with `MAP_POPULATE`, which put all of its
  pages into the linker's page table at once: 45,000 for the debug link's 185 MB, a fifth of the read stage. But the
  processes that write the output are forked, and a forked process starts without the pages of a file's mapping,
  whatever its maker had: they ask for each again, and the linker itself reads little more than the tables at the end
  of each object, the relocations of the code and the strings that it merges. The mapping is now made without them;
  a link that writes by itself (`--threads=1`, one processor, `-r`) asks for an object's at once
  (`NfldCodec.read_ahead`, `madvise(MADV_POPULATE_READ)`), which costs less than a fault for every sixteen. The debug
  link's read went from 16.0 to 13.5 ms of processor time and the PIE link's from 7.8 to 5.8 ms; the later stages of
  the linker's own process take 0.3 ms more each for the faults. Whole links, medians of 40 alternating runs on a busy
  machine, three times over: the debug link 3 to 4 ms less wall time (139 to 135, 88 to 85) and 2 ms less processor
  time of all its processes, the PIE link 2 to 3 ms less (63 to 60), `--threads=1` 3 ms less (131 to 128).
- Thin archives, and debug sections compressed with zlib or zstd (`Nfld::Inflate`, `Nfld::Zstd` in `scripts/nfld-zstd.rb`, as
  mrbbc's runtime has neither library). Matches of the zstd text are copied in slices below 128 bytes: the runtime shares a longer
  slice of a String, and appending to the String then copies all of it, which made one link take a second more.
- Objects of 65280 sections and more.

rustc (programs and cdylibs), Go's external linking with cgo, gcc's and clang's sanitizers, `-pg` and `--coverage` link with it.

## Options that builds use

- `--gc-sections`, `--print-gc-sections`: a section stays when the entry, `-u`, a name that other files can see, a constructor, a note
  or a retained section (`__attribute__((retain))`) reaches it through relocations. A function's `.eh_frame` record and its
  exception table live and go with it, a COMDAT group goes as a whole, and `__start_NAME` keeps every section `NAME`
  (`-z start-stop-gc`: it does not). Debug information does not keep anything; what it says about a dropped function becomes 0.
- `--version-script`: hidden names, versions with the ones they follow (`.gnu.version_d`), `.symver`'s `name@V` and `name@@V`. Patterns of
  C++ names as they are written (`extern "C++"`) are refused.
- `--icf=all` and `--icf=safe`, `--print-icf-sections`: functions' sections (`.text*`, best with `-ffunction-sections`) with the
  same bytes, relocations and unwind information become one, mutually recursive ones too. `safe` keeps apart every function
  that another file can see by name, that a relocation other than a direct call or jump refers to, or whose code takes an
  address within itself; gcc marks no address-significance, so this folds less than clang's `.llvm_addrsig` would allow
  (which is not read), and little on RISC-V. Read-only data is not folded, and nothing is with a linker script or `-r`.
- `--dynamic-list`, `--export-dynamic-symbol`, `--exclude-libs`.
- `--wrap`, `--defsym` (a number, or a symbol and numbers added), `-z muldefs`, `--unresolved-symbols=ignore-all`,
  `--warn-unresolved-symbols` (such a name is 0).
- `--build-id`: the first bytes of a SHA-256 of the output, as many as the hash that was asked for has; also `uuid`, `0xHEX`.
  With no hash named (as `gcc` passes it), and for `fast` and `tree`, the SHA-256 is of each slice's CRC-32, Adler-32 and
  size and not of its bytes: SHA-256 was a tenth of a debug link's processor time even with the processor's instructions,
  and the two checksums take about half of that (`NfldCodec.sums`: C in `nfld-codec.c` for the compiled linker, with
  carry-less multiplication and vector sums on x86-64, in 512-bit registers where the processor has AVX-512 and VPCLMULQDQ:
  the same numbers, 30 GB/s in place of 14 over bytes in the cache; CRuby's Zlib, or nfld's own in Ruby, under CRuby). Such an ID tells one output from another (64 bits a slice) but is not a
  cryptographic hash of the file, as `mold`'s and `lld`'s `fast` are not either; `sha1`, `sha256` and `md5` still are.
- `--hash-style=sysv`, `gnu` and `both`; `-Map`; `-z stack-size`; `--sysroot`.
- `--dependency-file`: a rule of `make` for the output with every file that was read, as GNU ld writes it.
- TLS descriptors (`-mtls-dialect=gnu2`): direct in a program, kept in a shared library.
- `--require-defined`, `--init`, `--fini`, `-y`, `--retain-symbols-file` (for `.symtab`), `--package-metadata`.
- `-f`, `-F`, `--audit`, `-P`, `--spare-dynamic-tags`, `--dynamic-list-data`, `--Bsymbolic-non-weak`,
  `--Bsymbolic-non-weak-functions`, `--Bno-symbolic`, `--no-icf`, `-z nodump`.
- `--start-lib`/`--end-lib`, `--undefined-glob`, `--unique`, `--reverse-sections`, `--shuffle-sections`, `-z nocopyreloc`.
  `-C` is not taken: the native build cannot change directory.
- `-x`, `--discard-all` (no local symbols in `.symtab`), `--hash-style=none`, `--section-align=NAME=N`, `--spare-program-headers`,
  `--noinhibit-exec` (an undefined name is a warning), `--error-rwx-segments`, `-z start-stop-visibility=hidden`. nfld already does
  what `-z execstack-if-needed` and `-z separate-loadable-segments` ask. `tests/nfld/mold-options.sh` has them.
- Options about warnings, statistics and how the process ends (`-w`, `--stats`, `--quick-exit`, ...) are accepted; `--perf` prints the stages' times ("Threads").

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
- A library's function is found at its first call, as with GNU ld (`.got.plt`, `.rela.plt`), so a library whose missing function is never
  called loads. With `-z now` (what some systems' gcc gives) it is found at the start, through a slot of the GOT that is then read-only.
- What a shared library needs and nothing has is a program's error, unless `--allow-shlib-undefined`: the libraries that libraries need are
  looked for in `-rpath-link`, `-rpath`, their own run path, `LD_LIBRARY_PATH`, `-L` and the system's directories. A library that needs one
  that is not found is not checked (GNU ld warns).
- An address in a read-only section that the dynamic linker has to write (`DT_TEXTREL`): a warning, nothing with `-z notext`, an error with
  `-z text`.

## Addresses

`-Ttext-segment` (`--image-base`) moves the program; `-Ttext`, `-Tdata`, `-Tbss` and `--section-start` give a section's address, which is not
to be before the sections that come before it. `-z max-page-size` aligns the segments, without filling the file.

## AArch64

The machine is that of the first object file, or `-m aarch64linux`; objects of the other are refused. `scripts/nfld-aarch64.rb`
(`Aarch64Linker`) has what differs from x86-64: the relocations, the PLT, the thread-local models. The rest is shared.

- A `GOT` load of a name that the output itself defines becomes an address (`adrp`+`add`). That is decided for a name in the whole
  link: every load of it changes alike, as the two instructions of a load need not be beside each other.
- Thread-local descriptors (the default there) and initial-exec loads become local-exec in a program. The thread pointer is before the
  variables: the first is at `tp + max(16, alignment)`.
- A call reaches 128 MB. Code beyond 64 MB gets islands, one after each 64 MB, with an `adrp`, `add`, `br` for each far target.
- `--fix-cortex-a53-843419`: an `adrp` in the last two words of a page before a load that the erratum breaks becomes an `adr`, or moves to
  an island when its page is more than 1 MB away. `--fix-cortex-a53-835769`: a multiply-accumulate right after a load or store that it does
  not wait for moves to an island.
- Functions with a calling convention of their own (`STO_AARCH64_VARIANT_PCS`) are marked for the dynamic linker (`DT_AARCH64_VARIANT_PCS`).
- Segments are aligned to 64 KB.

- Branch protection (`-mbranch-protection`): the output is marked (`.note.gnu.property`) with what every object is marked with, or with BTI by
  `-z force-bti`, which names the objects that are not. In an output marked for BTI the PLT's entries begin with `bti c`, and an island that
  jumps to a function without one goes through a `bti c` in the island next to that function. `-z pac-plt` gives the PLT entries
  that check the slots' signatures, for a dynamic linker that signs them (glibc does not).

## macOS on arm64

```
clang++ -B scripts/nfld-bin main.o other.o -o prog
```

`-arch`, `-platform_version` or `-syslibroot` on the command line makes it Apple's: `scripts/nfld-macho.rb` reads the options and the inputs
(object files, archives, fat files, `.tbd` stubs and dynamic libraries), `scripts/nfld-macho-link.rb` (`MachLinker`) links.

- Sections are cut at their symbols, so `-dead_strip` drops functions and data one by one; equal strings and constants are one.
- What the program takes from libraries is written as chained fixups, for macOS 11 and later. Weak definitions (inline functions, templates,
  `operator new`) are one for the program and its libraries.
- `__unwind_info` from the objects' compact unwind information; a function that has none keeps its `__eh_frame` record.
- Objective-C: method call stubs, categories, `-ObjC`, `-framework`.
- `-dylib`, `-bundle` with `-bundle_loader`, `-undefined dynamic_lookup`, exported and unexported names, `-alias`, `-force_load`, `-sectcreate`,
  `-sectalign`, `-map`, `-headerpad`, weak and re-exported libraries, `-rpath`.
- A call of more than 128 MB goes through an island, as on AArch64 Linux.
- `-order_file` puts the functions and variables it names first; the strings in it are passed over. `-dependency_info` writes what Xcode reads:
  the files that were read, those that were looked for, and the output.
- `-r` (`scripts/nfld-macho-partial.rb`, `MachPartial`): one of several equal inline functions stays, names that are private to the output
  become the file's own unless `-keep_private_externs`, and the debug map is carried to the program that is linked of it. Not with
  `-dead_strip`, which Apple's ld refuses too.
- iOS, tvOS, watchOS, visionOS, their simulators and Mac Catalyst (`-platform_version`, `PLATFORMS`), from the first version whose dyld reads
  chained fixups (iOS 13.4). As with Apple's ld, a program for a device has `LC_ENCRYPTION_INFO_64` and no signature. A
  program for the iOS 18 simulator was run there; those for devices were only compared by their load commands.
- For libraries: `-init`, `-umbrella`, `-allowable_client`, `-sub_library`, `-reexported_symbols_list` and `-alias` of a library's function,
  `-upward-l`, `-interposable`, `-flat_namespace`, `-rename_section`, `-rename_segment`, `-segprot`. A constructor is a pointer of
  `__mod_init_func`, not a place in Apple's `__init_offsets`.
- The debug map that `dsymutil` and `lldb` follow to the objects, a UUID that is a hash of the output, and the ad-hoc signature that
  arm64 requires.

Accepted and ignored: `-lto_library` and others that change neither what
the program does nor whether it links (`MACH_IGNORED`).
Left to Apple's ld with exit status 3: clang's LTO objects, `x86_64`, `arm64e`, DriverKit, one output for two platforms,
`-no_fixup_chains`.

A program of 5 MB (`mrbbc_lower` with `-g`) takes the native build 0.07 s of processor time and Apple's ld 0.05 s. Most of it is reading the
objects' relocations, the SDK's text stubs, and the hashes of the signature, for which mrbbc's `Digest::SHA256` uses the processor's instructions.

## Link-time optimization with gcc

`gcc -flto` gives the linker `-plugin-opt=.../lto-wrapper`; then `scripts/nfld-lto.rb` links objects that have gcc's trees (with
`-ffat-lto-objects` too). gcc's plugin itself, a shared library, is not used. The link is done twice:

1. The inputs are read with the names in the trees' tables (`.gnu.lto_.symtab.*`). For each name nfld writes who defines it and whether
   something else than the trees asks for it, and runs `lto-wrapper`, which compiles the trees and prints the object files it made.
2. The inputs are read again, with these object files in the place of the first tree and nothing in that of the others.

What the trees ask for stays in the link though the optimized code may not use it, as with GNU ld. Left to the system's linker: `--wrap`, `-r`, `-T`,
code for accelerators, and optimized code that needs a tree which the first link did not (a `memcpy` of one's own in an archive).

## Linker scripts

`-T FILE` (`scripts/nfld-script.rb`) is GNU ld's language: `SECTIONS` with patterns (`KEEP`, `SORT*`, `EXCLUDE_FILE`, `ARCHIVE:FILE`), `/DISCARD/`,
`AT`, `ALIGN`, `SUBALIGN`, `NOLOAD`, fills and data (`BYTE` ... `ASCIZ`), `MEMORY` with `> REGION AT > REGION`, `PHDRS`, `PROVIDE`, `ASSERT`, `ENTRY`,
`INPUT`, `GROUP`, `EXTERN`, `INCLUDE`, `VERSION`, `REGION_ALIAS`, `INSERT` (into the layout of ld's default script) and the expressions. It links what
GNU ld's own default scripts (`ld --verbose`) say, a microcontroller's flash and RAM, a kernel at -2 GiB, a vDSO, and cosmopolitan's `ape.lds`.
The module `Scripted` gives a machine's linker the layout that the script says: `ScriptLinker` for x86-64, `Aarch64ScriptLinker` for AArch64.
Without `-T` nothing changes.

- The addresses are worked out again until nothing moves, as `SIZEOF` and names may come before what they stand for.
- A value is relative to a section inside of its braces, and an address outside of them, by GNU ld's rules: `x = . - start` differs.
- A section that no pattern takes goes after the last one like it, as with GNU ld. Gaps in x86-64's code are filled with its no-operations.
- A `--defsym` after the `-T` of a name that the script defines too is the last word on it, but the script does not see it.
- `. = ...` backwards in a section, a full memory region, sections in the same place, unknown names: errors.
- What differs from GNU ld: sections on one page with the same access may share a segment where ld makes two, and the sizes of the dynamic
  tables do (nfld's are smaller).
- On AArch64 the linker's own code (for branches over 128 MB and Cortex-A53's errata) goes into the pattern that took the code, after each
  64 MB of it and after the last, so a name that the script defines after the pattern is after it too. A branch over 4 GB (a kernel's high
  half) goes through a 64-bit distance. Gaps in code are zeros, as with GNU ld, unless the script has a fill.
- Exit status 3: `OVERLAY`, `NOCROSSREFS`, `READONLY` and `TYPE` of a section, `REVERSE`, `INPUT_SECTION_FLAGS`, a file name in a pattern that is not in the
  command line, `-r`, other formats than the machine's (`elf64-x86-64`, `elf64-littleaarch64`), riscv64's too, the linker's own names (`_DYNAMIC`) in an expression.

## RISC-V

riscv64 programs and shared libraries are linked too (`riscv64-linux-gnu-gcc`, static, PIE or not, `-shared`):
`scripts/nfld-riscv.rb`. The objects say what the program is for, and one for another machine, or with another float ABI,
is an error.

- Bytes go out of code once, after a first layout, with the symbols and relocations moved; then it is laid out again.
  `R_RISCV_ALIGN` is the one relaxation a linker has to do: the assembler leaves the longest padding an alignment may need.
- A call (`auipc`, `jalr`) within 1 MiB of its target becomes a `jal`, unless `--no-relax`. That is one pass, not GNU ld's
  repeated ones, and nothing else is relaxed (no `c.j`, nothing addressed from `gp` or `tp`); the code of the programs
  compared is within 1% of GNU ld's.
- TLS keeps what the compiler wrote; the GOT slots of a general-dynamic access hold module 1.
- An IFUNC gets a PLT entry and `R_RISCV_IRELATIVE`. `.riscv.attributes` is dropped.
- Every PLT slot is filled when the program is loaded (no lazy binding, as with `-z now`, so no PLT header).
- In a program that moves, the `auipc` for a weak name that nothing defines becomes a `lui` of 0, as GNU ld does.
- TLS descriptors (`-mtls-dialect=desc`, clang) become local-exec in a program, initial-exec for a library's variable, without
  cutting the instructions that are then no-operations. A shared library with them is left to another linker.
- `-r` keeps the relocations, `R_RISCV_ALIGN` and `R_RISCV_RELAX` among them, for the last link, and fills the gaps in code
  with no-operations. `--emit-relocs` keeps the `.L` labels that `%pcrel_lo` names.
- The output's symbol table asks for a local symbol's name before the symbol (`ObjectFile#name_kind`): RISC-V code has a `.L`
  label at every other instruction, which a link without `--emit-relocs` drops, and making an object for each was 40% of a
  static C++ link's time.
- `-static-pie` is untested: the cross C library has no `rcrt1.o`.

**Relaxation** (one pass, only what the assembler marked `R_RISCV_RELAX`; `--no-relax` turns it off): a call becomes `c.j` or
rv32's `c.jal` within its output section, else `jal`; with a script, a call into another section only if all the program's code
could not push it out of reach. A thread variable within 2 KiB of `tp` needs no `lui` and `add`, and data within 2 KiB of `gp`
no `lui` or `auipc` (not in PIE or shared libraries, with `--emit-relocs`, or with `--no-relax-gp`; `.sdata` and `.sbss` are
placed beside each other for it). GNU ld goes over the code again and again, so it still finds a few more calls in a program
of more than a megabyte.

Where a byte went once others were cut (`ObjectFile#riscv_place`, a search among the section's cuts) is asked for every
relocation of the code, every symbol in it (an object of libstdc++ has thousands of `.L` labels) and every addend against its
section symbols: 720 000 times for a static C++ program of 2.5 MB, a quarter of the relaxation, which is the longest stage of
that link. The compiled linker's search is a function of `scripts/nfld-codec.c` (`NfldCodec.riscv_place`); a symbol of no size,
as a label is, is asked for once and not for its end too (290 000 fewer); the relocations of a section, which are in the order
of their places as the cuts are, are moved by one walk along both; and the local symbols that exist as objects (few of the
labels) are gone through by number, the section's cut looked up when the section changes. That link's processor time went
from 297 to 273 ms on four processors and from 239 to 213 ms on one (alternating runs on a busy machine, so the times are
about twice a quiet one's), with the same output.

The compiled linker reads a RISC-V table where it is, as x86-64's, and has the plain relocations applied in runs by a function
of `scripts/nfld-codec.c` (`Linker#riscv_relocate_words`, `NfldCodec.riscv_relocs`): those that write nothing (`RELAX`, `ALIGN`,
`TPREL_ADD`, `NONE`, and `SET_ULEB128`, which waits for its `SUB_ULEB128`), and `32`, `64`, `BRANCH`, `JAL`, `RVC_BRANCH`,
`RVC_JUMP`, `ADD8` to `SUB64`, `SUB6`, `SET6` to `SET32` and `32_PCREL` against a symbol whose address the object's table has.
The Ruby loop puts an address there the first time, and only when it is what a word and a jump both take: the symbol is
defined, is no merged string and has no PLT entry that is not its address. The function stops at any other relocation, at a
distance that does not fit and at a place outside the bytes, and the Ruby code does that one as before (`riscv_apply`, with
its errors); they come in the table's order either way, so an `ADD32` and its `SUB32` on the same word do too. What is left
to Ruby are the relocations that need another one or the GOT: `PCREL_LO12` and `SUB_ULEB128` (their pair), `GOT_HI20`,
`PCREL_HI20`, calls, TLS. Of the static C++ program's 161 000 relocations the function takes 118 000 (50 000 of them `RELAX`);
that program has no debug information, whose `32` against merged strings would stay in Ruby. The write's samples on one processor went from 1 870 to 1 470 and
the link's processor time from 202 to 197 ms (272 to 263 on four), with the same output; CRuby keeps the Array of a piece's
words. An instruction's bits are read and written as one word (`riscv_bits`), not byte by byte.

**rv32** (`-m elf32lriscv`, `scripts/nfld-elf32.rb`): static programs at fixed addresses. An object is widened to ELF64 as it is
read and the output narrowed at the end, so the linking is riscv64's; a GOT slot stays 8 bytes, of which `lw` reads the low
word. Left to another linker: shared libraries and PIE, general-dynamic TLS (`-fPIC` objects with thread-local variables),
IFUNC, `-r`, `--emit-relocs`, `--gdb-index`, and compressed or separate debug sections.

**Linker scripts** (`-T`) work for riscv64 and rv32, picolibc's `picolibc.ld` among them. Relaxation runs after the script's
layout and lays it out again.

`-z pack-relative-relocs` puts the relative relocations at even addresses in `.relr.dyn` (with the version
`GLIBC_ABI_DT_RELR` needed of `libc.so`); a `libc.so` that does not define that version keeps them in `.rela.dyn`. The
encoding is per output section, so it needs no second layout. `--pack-dyn-relocs=relr` and `none` say the same.

## Relocations kept, unpaged and flat outputs

`scripts/nfld-emit.rb`. `--emit-relocs` and `-n`/`-N` are for x86-64 and riscv64; none of the three goes with `-r`.

- `-q`, `--emit-relocs`: a `.rela` section for each output section with relocations, against the output's symbol table, which
  gets a symbol for each section. As GNU ld: a symbol the table does not have is its section's with the place in the addend,
  a relocation of a dropped function (debug information) is `R_X86_64_NONE`, thread-local ones keep their type, and a load
  through the GOT that was made direct is `R_X86_64_PC32`. Which instruction nfld makes of such a load differs from GNU ld
  in a program that does not move (GNU ld: `mov $foo`, `R_X86_64_32S`; nfld: `lea`). Not with `--strip-all`.
- `-n`, `--nmagic`, `-N`, `--omagic`: static links with one `PT_LOAD` that has every section, packed by their alignments, and
  neither the ELF header nor the program headers (so `__ehdr_start` is undefined, and a glibc program does not link, as with
  GNU ld). `-N` marks the code writable too. `-Ttext`, `-Tdata` and `--section-start` may put a section before the ones it
  follows; it gets a segment of its own. With a linker script the script's segments stay and only the headers are left out.
  Refused with `-shared` and `-pie`.
- `--oformat=binary`: what `objcopy -O binary` makes of the output, gaps zero, by load address. With a linker script that is
  what GNU ld writes; without one, GNU ld's image starts with other sections than nfld's.

## Separate debug files

`--separate-debug-file[=FILE]` (`scripts/nfld-debugfile.rb`; `OUTPUT.dbg` by default) splits the output after it is written, as mold
lays it out: the program loses the debug sections and `.symtab`, and `.gnu_debuglink` names the debug file (its base name and its
CRC), which gdb looks for beside the program. The debug file has all the sections, the program's as `NOBITS` but for the notes, so
both have the build ID. It is not done with `-r`, `--oformat=binary` or `--emit-relocs`, and nothing runs in the background
(`--detach` changes nothing).

## What it does not do

An error with exit status 3: some commands of linker scripts (above), other machines, clang's LTO objects, a `-r` output of more than 65279
sections, a section's address before the ones that precede it (but with `-n` or `-N`), options nfld does not know.

Accepted and ignored: `-O1` and up, and
`-z cet-report=error` (nfld does not look at the objects' CET marks).

## The index for gdb

`--gdb-index` (`scripts/nfld-gdb-index.rb`) appends `.gdb_index` (version 7) to the written output, as `mold` builds it: the
compilation units, their address ranges and the names of `.debug_gnu_pubnames` and `.debug_gnu_pubtypes`, so the objects need
`-ggnu-pubnames`. Unlike `mold` it keeps those two sections, and it writes no index, with a warning, when a unit with code has
no names, for type units (`-fdebug-types-section`) and for 64-bit DWARF: gdb trusts an index for every name. One process builds it,
about 95 ms for the 45,000 names of `tools/pathb-cg` where `mold` takes 7. Only the index, the new `.shstrtab` and the section
headers are written, over the old headers at the file's end: the output's other bytes stay as they were written.

## Compressed debug sections

The processes that write the output compress the debug sections they relocate, a slice of about 2 MiB at a time in shards of
1 MiB, so that their bytes are never written as they are; the parent puts the shards together and writes what follows the
loaded part again. (A section below 64 KiB is written first and compressed after; when a large one does not get smaller, the
output is written again, whole.) The build ID is thus not the one of the same link without compression. As mold does, `zlib` (and `zlib-gabi`) is the system's zlib at
level 1 and `zstd` its libzstd at level 3: the compiled linker opens them with `dlopen` (`scripts/nfld-codec.c`, called
through mrbbc's `--module-natives`), CRuby through `zlib` and `fiddle` (`scripts/nfld-codec-ruby.rb`), so both write the
same bytes. A zlib shard ends with a sync flush; a zstd shard is a frame.

Without the library (or with `NFLD_BUILTIN_CODEC` set) nfld compresses by itself, slower and larger for `zstd`, smaller for
`zlib`: a DEFLATE compressor (`scripts/nfld-deflate.rb`) and a Zstandard one (`Nfld::ZstdOut`, `scripts/nfld-zstd-out.rb`).
Under Bundler, CRuby has no `fiddle` unless the Gemfile names it, and then its `zstd` output is that one.

| 134 MB link, 4 processors | plain | zlib | zstd |
|---|---|---|---|
| nfld (native) | 0.15 s, 64.1 MB | 0.44 s, 24.1 MB | 0.33 s, 20.5 MB |
| mold 3.1 | 0.09 s, 63.5 MB | 0.14 s, 28.8 MB | 0.14 s, 20.4 MB |
| GNU ld | 0.41 s | 2.3 s, 21.8 MB | |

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
s): the inputs are mapped into memory (`map_reads` in scripts/nfcxx-mrbbc.rb), a relocation's word is one store and its table is read in place (WORD_STORE
and WORD_LOAD in docs/notes/mrbbc-pathb.md), and the output is written by several processes.

`scripts/nfld-bin/ld` starts the native build with `GLIBC_TUNABLES=glibc.malloc.hugetlb=1`, so that malloc asks for huge
pages where they are given on request (`transparent_hugepage` `madvise`). The 134 MB link took 144 ms rather than 155 ms
(31 alternating runs) with 18,000 page faults rather than 44,000, and 6 MB more memory at most. Running the executable
itself does not set it.

It also sets `UV_USE_IO_URING=0`. libuv 1.48 starts an io_uring for each process of a link, with a kernel thread that polls
it on a processor the other processes want. Without it the same link took 134 ms rather than 141 ms, with zstd 259 ms
rather than 268 ms (medians of 61 alternating runs, 4 processors).

## Several processes

mrbbc's `Thread`s are green ones, which take turns on one processor, so nfld forks to write the output (`write_with_others`); what
it does on the runtime's worker threads is under "Threads" below. When every address is known, the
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
one symbol table, which is most of the work. That needs threads that share memory ("Threads").

Memory that the processes share (`Klass.shared` of `mrbbc-packed-struct.md`) does not change that. A scan by four processes that
wrote the relocations worth a look (89 000) into such an array, for the first process to act on in order, took 18 to 22 ms
where one process takes 12 to 13: the children alone took 14 to 16. As the slices' queue it could save about 1.4 µs a slice.

**The output file is mapped.** The compiled linker maps the output for writing (`Linker#map_output`, `NfldCodec.out_map`,
the runtime's `mrbbc_str_map_file`): a String whose bytes are the file's, which cannot grow and of which no view is made. A
slice's sections are copied there (`NfldCodec.out_copy`) and relocated in place, by whichever process takes the slice, in
place of a String of the slice that is then written: one copy of the output less. The String ends with a page, so that the
byte after it is not the file's; the file is cut to its length afterwards (`NfldCodec.out_cut`). Not under CRuby, for a
machine whose relocation moves bytes (RISC-V) or patches (AArch64), with compressed debug sections (the file is written
twice), `--oformat=binary`, or `--no-mmap-output-file`; the bytes are the same either way (`tests/nfld/mold-options.sh`).
Debug link 103 to 99 ms, PIE 75 to 68 ms; in plain C the same change is 22 to 17.5 ms for 64 MB by four processes, and a
mapping without `posix_fallocate` is slower than `pwrite`.

A slice is 8 MB and is gone over three times: copied, relocated, summed for the build ID. `write_mapped` does the three for
a run of sections at a time (`RUN`, 256 KB of sections or one larger section; the parts of a section that was cut stay in
one run), so the second and third find the bytes in the processor's cache, and `NfldCodec.sums` takes the sums of the
bytes before a run and goes on from them: the slice's sums, and so the build ID, are what they were. With the 512-bit
sums a debug link of 70 MB spends 155 samples of 5000 in the checksums where it spent 335, and 605 in
`NfldCodec.relocs` where it spent 685; its processor time went from 160 to 153 ms and the write from 89 to 81 ms (medians
of 41 alternating runs on a machine that other jobs were using). A PIE link without `--build-id` has the relocations' part
only (650 samples to 520).

**No `Symbol_` for a dropped function.** A C++ object has an `.eh_frame` record and debug information for each inline
function, and the linker keeps one file's copy of each: in a debug link of 43 objects 7200 of 7500 records are about a
function that went with its group. Whether a record stays was asked of `obj.symbol(i).kind`, which made a `Symbol_` (some 30
instance variables) for a section symbol that nothing else names; that was a third of the `assign` stage, most of which is `split_eh_frame`. `ObjectFile#dropped?`
answers from the symbol's word and its section with no `Symbol_`, and the three places that met such a symbol ask it
first: `split_eh_frame`, `scan_object` (x86-64's PC32 in `.eh_frame`, for which `scan_one` does nothing) and
`relocate_words` (a debug section's 64- and 32-bit word, which becomes `DROPPED` in the object's table of addresses).
All three are needed: with the first alone the symbols were made in `scan`, and with the first two in the write's
processes, each on pages of its own, which cost more than was saved (processor time 158 to 166 ms). With the three,
the first process makes 4123 symbols where it made 13659, `assign` went from 5.7 to 3.7 ms, `scan` from 4.2 to 3.3 ms and the processor time from 163 to
158 ms (medians of 61 and 41 alternating runs, other jobs on the machine); the output is the same. A PIE link with few
such records is as it was.

**No libuv loop in the writers.** `mrbbc_uv_fork` renewed libuv's default loop in every child, which made one in a
process that had none. libuv 1.45 to 1.48 start an io_uring with a polling kernel thread per loop (`iou-sqp-PID` in a
profile, 4% of a debug link's samples), so each writer took a processor from another. A child now renews the loop only
when the process has asked for it (`uv_the_loop`): debug link 126 to 113 ms, PIE 92 to 80 ms.

## Threads

On Linux the native build has the runtime's worker threads (`threads: true` in scripts/nfcxx-mrbbc.rb, `docs/notes/mrbbc-thread-ractor.md`):
a `ThreadRactor` there is a thread that reads the linker's objects where they are, and what it makes is the linker's afterwards.
`ParallelMap` (scripts/parallel_map.rb) runs a block on such threads when it finds them and on forked processes otherwise (CRuby,
another system, `PARALLEL_MAP_FORK=1`). A thread's block may write only what it makes and what no other thread reads or writes.

- The strings of the debug sections are looked up by threads (`new_strings`), which send nothing back through a pipe.
- RISC-V: each object is relaxed on a thread (`riscv_relax_objects`). An object's part writes its own bytes, sections and local
  symbols, and reads of the others only the sections' addresses and the global symbols, which move after all the parts. Processes
  could not do this: what they change stays theirs.
- RISC-V: the scan of the relocations (`scan`) is split in two. Threads find, object by object, the relocations that may need
  something beside their own word (`scan_places`: a symbol of another module, a GOT or PLT entry, an error), which writes only
  the object's local symbols; the first thread then does what those need, in the order of the files, so the GOT and the PLT
  are laid out as before. Its objects have several relocations an instruction, nearly all of them branches, `%pcrel_lo`s and
  marks for relaxing against symbols of the program itself (`riscv_quiet`): the scan of a static C++ link went from 62 ms to
  40 ms. x86-64 and AArch64 keep the single pass (`scan_object`): theirs takes 6 ms for a debug link, and 12 ms with threads.
- The shards of a compressed debug section and the pieces of a debug file's CRC go to threads as they went to processes.
- The output is still written by processes (`write_with_others`): a slice's relocations are applied by code that keeps notes
  in the linker's objects (an error's list, a section's unpacked strings), which processes may and threads may not.

A slice's cost counts a RISC-V relocation as 240 bytes, four times x86-64's (`RISCV_RELOCATION_COST`): they are applied
one by one from an Array of the table's words. With the lower cost a static C++ program of 2.5 MB was two slices' worth, so two
of four processors wrote it; with all four the write went from 71 ms to 50 ms. (The build ID hashes the slices' digests, so it
is another one for the same program than before; it does not depend on the number of jobs.)

The output is the same with threads, with processes and with one of either (20 links of each of seven kinds, against the
processes' output). The C functions of scripts/nfld-codec.c find the system's zlib and zstd with `pthread_once`: without it a thread
could see another's half-made answer and compress with the linker's own code, which the tests of compressed sections caught
once in three runs.

### Merging strings

Mergeable strings are merged by the compiled linker with a table of `scripts/nfld-codec.c` (`Linker#merge_native`,
`NfldCodec.strs_new` and its three calls), by several threads from a megabyte of them on (a debug link's `.debug_str`);
CRuby's linker merges with a Hash (`merge`, `merge_apart`). Both put the same strings at the same places, in the same order
of sections and runs.

- The Hash took a String for each string of the input, and a lookup missed the cache three times (the Hash's index, its keys,
  the key's String): the lookup alone was 5% of a debug link's samples, and the new Strings' pages another share.
- The table hashes a string where it lies in the input. A slot is 64 bits, 32 of the hash beside the place, so a lookup that
  finds its string reads one slot and compares the bytes once.
- The threads only read the table and list what it lacks in a table of their own, as `new_strings` does with a Hash; the
  first thread then takes those lists in the order of the runs.
- What a call gives for a section is what a place is looked up in (`NfldCodec.strs_place`, `StringPlaces#merged_at`): each
  string's start beside its place, and for each 32 bytes of the section its last string. Before, a call gave the places
  alone, and each process that writes read its sections again to find the starts and kept them in Arrays; the lookup
  and that were a tenth of the debug link's processor time (357 ms to 319 ms, the write 104 ms to 85 ms and 109 ms to
  93 ms in two sets of 25 alternating runs; the merge is 2 ms to 4 ms slower for the larger words).
- The debug link of "Speed": the merge 42 ms to 19 ms, the link 162 ms to 143 ms, processor time 391 ms to 345 ms (15
  alternating runs). With `--threads=1` the merge is 25 ms.
- Where the stage's time was (2026-12-31, the debug link, 41 objects with 23 MB of `.debug_str` that merge to 0.57 MB: 17 ms
  of 67): the threads' lookups 6.4 ms, the first start of the three threads 3.4 ms, this thread's first share 2.1 ms,
  `move_symbols` 2.0 ms, and the small sections (`.debug_line_str`, `.rodata.str*`, `.comment`), which went through the
  Hash, 2.8 ms. On one thread the lookups take 19 ms, 55 ns a string of 68 bytes on average.
  - The small sections use the table too, on this thread alone.
  - `move_symbols` asks `NfldCodec.syms_in` which symbols of a file can be in a merged section (not a section's own
    symbol, and in a section that was merged): for a compiler's objects that is none, since the labels of its strings are
    not in the symbol table. It looked at every symbol of every such file.
  - The hash takes 16 bytes a multiplication (a 128-bit product, its halves folded), and the index of each 32 bytes is
    written as the strings are found, not in a second walk over them: together 1 ms of the 19 on one thread. What is left
    there is mostly the branches that depend on a string's length (where it ends, how long the hash and the comparison
    run), which the processor cannot foresee.
  - A thread's start is the clearing of its own state, 3.3 MB for nfld, most of it the caches of the instance variable
    sites: the runtime now asks for that part of a new stack in large pages (`worker_state_ahead` in mrbrt.c), two faults
    for the clearing and not 800, and the first start of three threads is 2.4 ms. Asking for the 4 KiB pages at once
    (`MADV_POPULATE_WRITE`) gained nothing: the time is the pages' clearing and accounting, not the faults' entry.

  The stage is 13 ms after these (16 to 13 in alternating runs of 21; the link 64 to 61 ms). A smaller state of a
  thread is what would gain more: the start is still a fifth of the stage.
- The state is smaller since (ACCESSOR_CELL, `docs/notes/mrbbc-pathb.md`): the sites of one accessor share a cell where
  the cells are a thread's own, and nfld's state went from 3.35 MB to 1.36 MB. The debug link 66 to 63 ms and its
  merge 12 to 10 ms, the RISC-V link 120 to 113 ms (21 alternating runs); on one thread they are not slower (109 and
  109 ms, 190 and 185 ms).
- `nfld_relocs` and the RISC-V routines read an address that is in the Array's word without the runtime's call
  (`mrbbc_int_read_here`), and the place of a merged string is looked up inside the loop: the three functions' share of
  a debug link's samples 22.1% to 20.9% (three profiles each).

### What threads did not help

- Parsing the objects of the command line ahead of their turn (sections and symbol table, which are a file's own): the
  read went from 32 ms to 37 ms for 46 objects. Most of the parse is new memory (the symbol table's words), and threads of one
  process take turns at the kernel for pages.
  Tried again when the symbol table was no longer unpacked (the files opened and their sections read by `ParallelMap`,
  the groups and the global symbols left for each file's turn): the first thread's samples in the read went from 26.6 to
  22.9 ms and the others added 14.2 ms; the read's processor time went from 15.7 to 23.4 ms, and it took longer on a busy
  machine (22 to 33 ms). Starting the threads costs the first thread what the others save it.
- Making the files' own symbols before the scan: no gain for RISC-V, slower for a debug link.
- The keys of `--icf` (each candidate's bytes, relocations and unwind records) by threads: 88 ms to 70 ms for one large object
  split into runs of candidates, 12 ms to 18 ms for 46 objects, and the keys then have to name symbols and sections by
  numbers that do not depend on the thread. Not kept.
- Splitting each object's `.eh_frame` for `--gc-sections` on threads: 7 ms became 9 ms or more.
- A stage of a few milliseconds loses to the threads' start. A thread begins with its own empty caches of method lookups, so
  its first calls all take the slow path, and the runtime clears the thread's copy of its state (3.3 MB for nfld) before it
  runs. The runtime keeps the stacks of joined workers for the next ones (`worker_stack_take` in mrbrt.c), which saves the
  page faults of that clearing from the second round on: 8.5 ms to 5.3 ms of thread creation in a debug link with
  `--gc-sections`.

`--perf` prints the time of each stage on stderr.

## Tests

`tests/nfld/run.sh` (with `options.sh`, the options above, and `script.sh`, the linker scripts, beside it) links programs and shared libraries with nfld and the system's linker, in every combination of the two, and
compares what they print, and checks each refusal.

`tests/nfld/programs.sh` links programs that others wrote, by the native build when it is fresh: the code generator `tools/pathb-cg` (600 KB
of C++, whose output for its own tests must be that of the system-linked one, and whose functions and lines `addr2line` must find), Lua
with a C module, from an archive and from a shared library, and programs with sanitizers, coverage and `-pg`.

On AArch64 `run.sh` runs `aarch64.sh` too: each relocation at its limits, far calls, the erratum. `tests/nfld/macos.sh` compares with Apple's
ld on a Mac, has Apple's tools check the output (`dyld_info`, `codesign`, `unwinddump`, `dsymutil`, `strip`), and tries each refusal.

The `nfld` job of `.github/workflows/ci.yml` runs the first two on Ubuntu 24.04 (x86-64 and arm64) with the native build and on 22.04 in
Ruby, and the last on macOS 15 with the native build, when the linker, its
tests, mrbbc or its runtime changes. There `NFLD_REQUIRE_NATIVE=1` and `NFLD_REQUIRE_TOOLS` turn what is missing into a failure.
