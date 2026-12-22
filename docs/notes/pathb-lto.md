# Path B link-time optimization (`-flto`)

`nfcxx -flto` and `nfcc -flto` on the Path B back end: the inliner and the other IR passes of `scripts/pathb-ir-opt.rb` run on
all the units of a link at once, not on each unit alone. x86-64 Linux (ELF). Test: `tests/lto/run.sh`. On the gcc backend
the option is gcc's own link-time optimization ("The gcc backend" below). Before, Path B accepted the option and ignored
it, and `nfcxx --backend=gcc -flto` failed ("eccp: unknown option: -flto").

    ./nfcxx -O2 -flto -c a.cpp -o a.o        # a.o: the object as without -flto, and the unit's IR in the section .nfcxx.lto
    ./nfcxx -O2 -flto -c b.cpp -o b.o
    ./nfcxx -flto a.o b.o -o prog            # a.o and b.o are compiled again as one module, then linked
    ./nfcxx -O2 -flto a.cpp b.cpp -o prog    # the same in one command
    NFCXX_LTO_VERBOSE=1 ./nfcxx -flto ...    # says on standard error which objects were merged and why another was not

`-flto=VALUE` is `-flto` (gcc's values choose its partitioning and its jobs; there is one partition here). `-fno-lto` undoes
it, and the last of the two wins. `NFCXX_LTO=1` is the option's environment fallback, for build systems that cannot change a
command line.

## What a compile does

`scripts/pathb-cc.rb --lto` (the drivers export `NFCXX_LTO=1`, which is the same) builds the object as always and then adds
one section to it with `objcopy`: `.nfcxx.lto`, flagged `SHF_EXCLUDE`, so the linker drops it from every program and
shared object. Its content is gzip of

    nfcxx-lto 1 OPTIONS      one line: the code options of this compile, separated by \x1f
    the IR text              as the front end wrote it, before the IR passes (after -funsigned-char's renaming)

A unit with GNU vector helpers (`docs/notes/pathb-vectors.md`: a native object of weak hidden functions that the IR calls)
gets a second section, `.nfcxx.lto.vh`, with that object's bytes; the link puts it next to the merged module's object.

The objects are "fat" in gcc's terms: each is a complete object. A link without `-flto`, a link by another driver, an archive
and `ld -r` all work on them as on any object, and every way the link-time step can fail ends in the ordinary link of the
same files.

OPTIONS are the options of `pathb-cc.rb` that change the code and that the compile of the merged module must repeat
(`LTO_SAME` in the script: `--pic`, `--no-pie`, `-g`, `--ir-opt=`, the vectorizer's, `-ffunction-sections`, `--asan`,
`--safe-pointers`, `--profile`, `--profile-ir`, ...). The front end's options (`-I`, `-D`, `-std=`, `-fsanitize=undefined`,
whose checks are IR statements) are not part of it: they are already in the IR. So AddressSanitizer units merge with each
other and not with plain units, and their module is compiled as they were (no inlining, the checks on every access).

The IR is not stored, with a message, for a `.cu` host unit and for the other targets (`--i386`, `--target=mingw64`,
`--target=csky`, Mach-O: see "What is not done").

## What a link does

The Path B link of both drivers hands its whole link command to `scripts/pathb-lto.rb` when `-flto` is on the command line.
That script

1. reads `.nfcxx.lto` from each `.o` argument (its own ELF section reader; an object that `ld -r` joined from several units
   is left alone);
2. runs the link once, into its temporary directory, with `-Wl,--trace` and a link map. The trace names every file the
   linker read (the start files and the C library too), and the map names the archive members it took. When that link
   fails (an undefined symbol, say), steps 3 and 6 are skipped and the real link reports the error;
3. reads the IR of the archive members the link took, for an archive named on the command line by its path or by `-lNAME`
   (its own `ar` reader; a thin archive and an archive with two members of one name are not looked into);
4. groups the units by their OPTIONS line. A group of one is left alone;
5. merges each group with `scripts/pathb-lto-merge.rb` (below);
6. for a program, collects with `nm` every symbol that the other files of the trace define or refer to, and merges again
   with `--internalize` (below);
7. compiles the merged module with `scripts/pathb-cc.rb --lto-ir=FILE OPTIONS`: no front end, then the same passes and the same
   route as a unit;
8. prints the link command with the first merged object replaced by the new one (and the vector helpers of the merged
   units), the other merged objects removed, and each archive that gave members replaced by a copy without them (`ar d`).

Then the driver runs that command. When the merge refuses or the merged module does not compile, the command is the one
given and a message names the reason.

Only the members the linker took are merged, because taking a member is what decides whether its definitions and its
static initializers are part of the program: `tests/lto/run.sh` has an archive whose other member defines `main` too.

## The merge

`scripts/pathb-lto-merge.rb -o merged.ir a.ir b.ir ...` works on the text: a line that starts with `(` starts a top-level
form (the printer indents everything else and escapes newlines in strings), so it needs no parser for the function bodies.
The grammar is `docs/notes/pathb-stage2.md`, section 6. The units stay in the link's order, each form in its unit's order,
so static initializers run in the order of the ordinary link.

| In the units | In the merged module |
| --- | --- |
| a `(static)` function or object, or a `(data ...)` string, whose name another merged unit also spells (as a definition, `&"f"` or `@"x"`) | renamed `NAME.ltoK` in its unit (K: the unit's index), at the definition and at each reference. A name no other unit spells keeps its name |
| `(weak)` (COMDAT) definitions of one symbol in several units | the first unit's is kept, as the link keeps one |
| a strong definition and a `(weak)` or `(weak attr)` one | the strong one; `(weak attr)` over `(weak)` |
| two strong definitions | no merge at all (exit 3): the ordinary link reports the duplicate |
| `(global ... (extern))` of an object another unit defines | dropped |
| `(global ... (extern))` in several units, none defines it | one; `(weak) (extern)` only when every unit that declares it does so weak |
| `(declare "f" (weak))` | dropped when a unit defines `f` or refers to it without the declaration (the reference is then strong, as the link would resolve it); else one |
| `(abi-type ...)`, `(x87-thunk call ...)` | once |
| `(x87-thunk entry "f" ...)` | with the definition of `f` that is kept |

A unit is left out of the merge, and stays the object it was, when

- its `(layout ...)` differs from the first unit's;
- it has a top-level form the script does not know (a newer front end);
- one of its `(abi-type ...)` differs from a merged unit's of the same name (two C units with different `struct S`);
- it needs a rename of a function or object and has an inline asm block (the template may spell the name), or the name
  belongs to an `(alias ...)` or an x87 thunk.

Why the renaming rule is "another unit spells the name", not "another unit defines it": unit A's `static int f()` and unit
B's call of an external `f()` that a third object defines would otherwise meet in one module, and B's call would bind to
A's function. `tests/lto/src/c1.c` and `c2.c` have that case (`outside`).

## Internal definitions

In a program, a function or object of the merged module that nothing else in the link names does not need to be a symbol.
`pathb-lto-merge.rb --internalize=FILE` marks such a definition `(static)`, strong or COMDAT, and the passes then treat it
as any internal one: dropped once every call of it is inlined, and inlined whatever its size when it has one call
(`find_called_once` of `scripts/pathb-ir-opt.rb`).

FILE lists the names that must stay: every symbol, defined or undefined, of every other file the linker read (`nm -g` of the
objects and archives, `nm -D` of the shared libraries; the members that joined the module are left out). Defined counts as
much as undefined: a program that defines `malloc` or `operator new` replaces the library's, and the library's own calls
must still reach it. `main` stays because the start file refers to it.

Nothing is made internal

- with `-shared`, `-r`, `-rdynamic`, or any link option outside a list of options known not to export or name symbols
  (`PLAIN*` in `scripts/pathb-lto.rb`: a `-Wl,--wrap=`, `-u`, a linker script or a version script turns the step off);
- for a `(weak attr)` definition (another file may override it), an alias and its target, a function with an x87 entry
  thunk, and a `(used)` or `(section ...)` definition;
- when a merged unit has an inline asm block, whose template may spell a name;
- when the link with the map failed, or `nm` fails on one of the files;
- with `NFCXX_LTO_INTERNALIZE=0`.

## The gcc backend

With `--backend=gcc` (and for a program that Path B does not build, which the driver builds again with gcc) `-flto` is
gcc's link-time optimization of EDG's generated C. `scripts/gcc-cc.rb`, the C compiler of that backend, reads `NFCXX_LTO`:

- **Compile.** The usual compile runs first: it stops at the assembly, and `scripts/weak-symbols.rb` appends the `.weak`
  directives (`docs/notes/multi-tu.md`). gcc's link-time step resolves symbols by what the intermediate code declares, not by
  those directives, so two units' copies of a member that is strong in the C would be a duplicate definition. A second
  compile therefore takes the C as EDG wrote it, with one `#pragma weak NAME` in front for every name that got a `.weak`
  directive, and `-flto -ffat-lto-objects`. Its assembly, with the directives again, is the object. The copy of the C
  without the COMDAT functions' weak attribute (filter 6 of the script, which lets gcc inline them inside a unit) is not
  used for it: at link time gcc knows which copy the link keeps and inlines a weak function itself.
- **Link.** `-flto=auto` is added to the link. `-fno-lto` at the link adds gcc's `-fno-lto`, which takes the objects' own
  code: gcc's linker plugin otherwise runs the step on any object that carries intermediate code, whatever the options.

The objects are fat here too, so they link by a driver that knows nothing of this. Not for clang as the C compiler, and not
on macOS (the weak attribute is what ld64 merges by).

`tests/multi-tu` (`main.cpp a.cpp b.cpp c.cpp`), gcc backend: `.text` 182,792 B plain, 180,976 B with `-flto`;
`tests/multi-tu/run.sh` passes with `NFCXX_LTO=1 NFCXX_BACKEND=gcc`.

## What is not done

- **Other targets.** The IR travels in a section of an x86-64 ELF object, and the link step runs where a driver links with
  `cc`: the hosted links of nfcxx and nfcc and the `--freestanding` link. Not done: i386 (`pathb-cc.rb --i386` has no
  driver link to hook), MinGW (`--target=mingw64`, COFF), C-SKY (`scripts/nfcxx-csky.rb`, its own link) and Mach-O. A
  compile for those stores no IR and says so only with `NFCXX_LTO_VERBOSE=1`. Neither a MinGW nor a C-SKY toolchain was at
  hand to test with.
- **Line numbers of inlined code.** With `-g`, the statements of a function inlined from another unit carry no line of
  their own, as inside one unit.
- **Slim objects.** Every unit is compiled twice, once at `-c` and once in the merged module, and the merged module is one
  `pathb-cc.rb` run on one core. `-fno-fat-lto-objects` is accepted and changes nothing.
- **`-shared`.** A Path B link of a shared object merges its objects like a program's. A call of an exported function from
  another unit of the library may then be inlined, so a definition that interposes it at load time does not reach that
  call: what the inliner already does inside one unit.
- The inliner's caps (`--max-growth`, `docs/notes/pathb-ir-passes.md`) are per module, so a merged module shares one budget.

## Measurements (2026-12-22, x86-64 Linux, this container)

`tools/qbe-as` (five C++ units, libstdc++ heavy), `-O2`:

| | plain link | `-flto` |
| --- | ---: | ---: |
| | plain link | `-flto`, `NFCXX_LTO_INTERNALIZE=0` | `-flto` |
| --- | ---: | ---: | ---: |
| compile of the five units | 43 s | 43 s (the IR section adds about 80 KB per object) | 43 s |
| link | 0.3 s | 27 s | 41 s |
| of which the IR passes on the merged module | | 17 s | 26 s |
| `.text` of the program | 459,641 B | 389,281 B (-15.3%) | 379,805 B (-17.4%) |
| assembling a 480 KB file, mean of 5 | 8 to 9 ms | 8 to 9 ms | not measured |

All three programs write the same object for that input. The size drops because each COMDAT function is compiled once for
the whole program and the pruning sees every unit; the run time of this program does not change. No larger program was
measured.

Internal definitions (4,148 here, 35 of them strong) make the link half as long again for 2.2% of the module's `.text`:
every function with one call is then inlined whatever its size, and the functions that take them in are long (147,000 IR
forms for the longest). Making only the 35 strong definitions internal was worse on both counts (larger than with none).
The step is on by default for the size, and `NFCXX_LTO_INTERNALIZE=0` is the faster link.

The first measurement of this link was 84 s (37.6 s with no internal definitions), 65 s of it in the IR passes, and a
profile put 73% of that in `--hoist-pure`'s analysis, not in the inliner: its sets of written and read roots were Arrays
joined with `|` at every store and load, which is quadratic in a long function, and its per-function fixed point swept
every form of the function once per round, registers first and stores after, 24 rounds for the longest. The sets are
Hashes now, a round reads only the lets and the statements that move an address, and after the first round both are taken
in one sweep in the function's order. The passes write the same IR as before for these two modules and for the 356 IR
files of `tests/pathb-ir`, `tests/pathb-ir-opt` and `tests/mruby/pathb-edge`; the change is in every Path B compile, not only
in a link (24 s to 17 s on the module without internal definitions).

`tests/multi-tu` (`main.cpp a.cpp b.cpp c.cpp`): `.text` 74,529 B plain, 61,946 B with `-flto`; `tests/multi-tu/run.sh` passes
with `NFCXX_LTO=1` in the environment.
