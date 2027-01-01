# Path B link-time optimization (`-flto`)

`nfcxx -flto` and `nfcc -flto` on the Path B back end: the inliner and the other IR passes of `scripts/pathb-ir-opt.rb` run on
all the units of a link at once, not on each unit alone. x86-64 and arm64 Linux (ELF), and by the sections
below arm64 macOS, Windows x64 and C-SKY. Test: `tests/lto/run.sh`. On the gcc backend
the option is gcc's own link-time optimization ("The gcc backend" below). Before, Path B accepted the option and ignored
it, and `nfcxx --backend=gcc -flto` failed ("eccp: unknown option: -flto").

    ./nfcxx -O2 -flto -c a.cpp -o a.o        # a.o: the object as without -flto, and the unit's IR in the section .nfcxx.lto
    ./nfcxx -O2 -flto -c b.cpp -o b.o
    ./nfcxx -flto a.o b.o -o prog            # a.o and b.o are compiled again as one module, then linked
    ./nfcxx -O2 -flto a.cpp b.cpp -o prog    # the same in one command
    NFCXX_LTO_VERBOSE=1 ./nfcxx -flto ...    # says on standard error which objects were merged and why another was not

    ./nfcxx -flto=thin a.o b.o -o prog       # no merge: each unit compiled with copies of what it calls of the other ("Thin")

`-flto=thin` is the thin mode; any other `-flto=VALUE` is `-flto` (gcc's values choose its partitioning and its jobs).
`-fno-lto` undoes it, and the last of the two wins. `NFCXX_LTO=1` is the option's environment fallback, for build systems that cannot change a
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
`--safe-pointers`, `--stack-protector=`, `--profile`, `--profile-ir`, ...). The front end's options (`-I`, `-D`, `-std=`, `-fsanitize=undefined`,
whose checks are IR statements) are not part of it: they are already in the IR. So AddressSanitizer units merge with each
other and not with plain units, and their module is compiled as they were (no inlining, the checks on every access).

The IR is not stored, with a message, for a `.cu` host unit and for the other targets.

## What a link does

The Path B link of both drivers hands its whole link command to `scripts/pathb-lto.rb` when `-flto` is on the command line.
That script

1. reads `.nfcxx.lto` from each `.o` argument (its own ELF section reader). An object that `ld -r` joined from several
   units has one stored unit per input, one gzip member after the other, and each is a unit of the link; the object stays
   whole unless all of them join (and it is not taken apart when its units have vector helpers);
2. runs the link once, into its temporary directory, with `-Wl,--trace` and a link map. The trace names every file the
   linker read (the start files and the C library too), and the map names the archive members it took. When that link
   fails (an undefined symbol, say), steps 3 and 6 are skipped and the real link reports the error;
3. reads the IR of the archive members the link took, for an archive named on the command line by its path or by `-lNAME`
   (its own `ar` reader; a thin archive's members are files of their own, which the map lists by their paths; an archive
   with two members of one name is not looked into);
4. groups the units by their OPTIONS line. A group of one is left alone;
5. merges each group with `scripts/pathb-lto-merge.rb` (below);
6. for a program, collects with `nm` every symbol that the other files of the trace define or refer to, and merges again
   with `--internalize` (below);
7. compiles the merged module with `scripts/pathb-cc.rb --lto-ir=FILE OPTIONS`: no front end, then the same passes and the same
   route as a unit;
8. compiles each slim unit that did not join, alone ("Slim objects" below);
9. prints the link command with the first merged object replaced by the new one (and the vector helpers of the merged
   units), the other merged objects removed, and each archive that gave members replaced by a copy without them (`ar d`;
   a new thin archive of the remaining members for a thin one).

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
| `(x87-thunk entry "f" ...)` | with the definition of `__nfcxx_ldr_f`, its code, that is kept |

A unit is left out of the merge, and stays the object it was, when

- its `(layout ...)` differs from the first unit's;
- it has a top-level form the script does not know (a newer front end), or a file-scope asm block with more than `.globl` lines;
- one of its `(abi-type ...)` differs from a merged unit's of the same name (two C units with different `struct S`);
- it needs a rename of a function or object that an inline asm template spells, or may spell (below), or the name
  belongs to an `(alias ...)` or an x87 thunk.

Why the renaming rule is "another unit spells the name", not "another unit defines it": unit A's `static int f()` and unit
B's call of an external `f()` that a third object defines would otherwise meet in one module, and B's call would bind to
A's function. `tests/lto/src/c1.c` and `c2.c` have that case (`outside`).

## Internal definitions

A function or object of the merged module that nothing else in the link names does not need to be a symbol.
`pathb-lto-merge.rb --internalize=FILE` marks such a definition `(static)`, strong or COMDAT, and the passes then treat it
as any internal one: dropped once every call of it is inlined, and inlined whatever its size when it has one call
(`find_called_once` of `scripts/pathb-ir-opt.rb`).

FILE lists the names that must stay: every symbol, defined or undefined, of every other file the linker read (`nm -g` of the
objects and archives, `nm -D` of the shared libraries; the members that joined the module are left out). Defined counts as
much as undefined: a program that defines `malloc` or `operator new` replaces the library's, and the library's own calls
must still reach it. `main` stays because the start file refers to it. And every dynamic symbol of the output of the trial
link (the one with a map): the linker itself says what `-shared`, `-rdynamic`, a version script or a dynamic list exports.
So a shared library keeps its interface, and what its version script makes local can be internal.

Nothing is made internal

- with `-r`, or any link option outside a list of options known to name no symbols, or only exported ones (`PLAIN*` and
  `EXPORT_WL` in `scripts/pathb-lto.rb`: a `-Wl,--wrap=`, `--defsym`, `-u` or a linker script turns the step off; an option
  whose value was a path, `-Wl,--dynamic-list=DIR/FILE`, was once let through unread, and the listed functions were lost);
- for a `(weak attr)` definition (another file may override it), an alias and its target, a function with an x87 entry
  thunk, and a `(used)` or `(section ...)` definition;
- for a name that is a word of an inline asm template, and for none at all when a template could put a name together: an operand
  printed next to a letter (`sym%c0`), an assembler macro (`asm_words` in `scripts/pathb-lto-merge.rb`). Any asm block once
  turned the step off, and macOS's `<libkern/OSByteOrder.h>`, with a `bswap` in it, is in most C++ units there;
- when the link with the map failed, or `nm` fails on one of the files;
- with `NFCXX_LTO_INTERNALIZE=0`.

## Partitions

The IR passes need the whole module; what follows them (SSA conversion, the e-graph pass, the QBE emitter, QBE, the
assembler) works function by function. So the merged module is compiled in three steps (`compile_parts` in
`scripts/pathb-lto.rb`):

1. `pathb-cc.rb --lto-ir=MODULE --lto-emit-ir=OPT` runs the IR passes and writes the module.
2. `scripts/pathb-lto-split.rb` cuts its functions, in the module's order, into parts of about the same amount of IR text.
   Part 0 also has every object and string of the module; the other parts declare the ones they name
   (`(global ... (extern))`). Nothing else changes: a function keeps its linkage.
3. Each part is compiled by `pathb-cc.rb --lto-ir=PART --ir-opt=none --lto-part=PREFIX`, all at once, and `ld -r` joins the
   objects in order.

Three things make a part differ from a module:

- **Internal names that cross a cut.** A `(static)` function or object, or a string, that another part names is a local
  symbol of its part's object. `objcopy --globalize-symbols` makes it global for the join and `--localize-symbols` makes it
  local again in the joined object, so the link sees what it would see of the whole module (the test compares the
  program's external symbols).
- **Pruning.** The emitter drops a definition nothing in its module reaches, and a definition that only another part names
  looks like one. The parts are emitted with `pathb-ssa-build --no-prune`; the IR passes have pruned the module already.
- **The nothrow analysis.** A call of a function from which no exception can leave needs no entry in the exception table,
  and the emitter finds those functions over the module (`nothrow_callees`). A part alone knows nothing of a callee in
  another part, and the tables grew by 41% (20,816 B to 29,448 B on the module below; listing only the noexcept functions
  of the other parts brought back 1,452 B). So the parts exchange facts (`pathb-ssa-build --nothrow-exchange=PREFIX`):
  after its SSA stage each part writes, for each of its functions, whether an exception may leave it whatever it calls
  and which functions it calls, and waits; the link step computes the fixed point over all the parts and answers each
  with the functions that let nothing out. The result is the whole module's analysis: the functions have the same sizes
  as in the whole compile and the tables are the same size. Only a function with exception tables reads the answer, so
  a part that has none (every part of a C unit) writes its facts and goes on without waiting: the parts reach that point
  0.43 to 0.70 s after their start on `sqlite3.c`, and each waited for the slowest.

There are more parts than processors (three times as many, at most 16; `NFCXX_LTO_PARTITIONS=N`, 0 for none;
`NFCXX_LTO_JOBS` for the processors), all started at once, because every part must reach the exchange before any goes on,
and because a part's time grows faster than its size. A module is not cut when its parts would have less than 200 KB of IR
text each, with one processor, with the sanitizers, the profilers or `--emitter=mruby` (their code is not per function),
and when a part does not compile: then the module is compiled whole, as before.

On the module of the measurements below (16.8 MB of IR after the passes, 12 parts, 4 processors) the code generation
goes from 21 s to 7.3 s and the link from 39.8 s to 30.3 s, measured together on a busier machine than the table's. What
bounds it is one function, `main` with everything inlined into it, 3.6 MB of IR text. The program is 248 bytes larger
(0.07%: padding between the parts, and one constant cell per part where the module had one), with the same external
symbols and the same output.

### A large unit's compile, too

The same cut is the back half of an ordinary compile (`scripts/pathb-cc.rb`, no `-flto` needed): when a unit's functions
are 1 MiB of IR text or more after the passes (`NFCXX_PARTS_MIN_IR`, 0 for never), `pathb-cc.rb` hands the module to
`pathb-lto.rb --parts=OPT.ir --obj=OBJ`, which splits it, compiles the parts and joins them. The passes write the parts
themselves (`pathb-ir-flat.rb --parts=N`, the same files as the splitter's; then `--cut=N` tells `pathb-lto.rb` that they
are there), so the module is not written, read and cut as text. The splitter is for what `pathb-ir-flat.rb` does not take
and for a link's module. A build runs several compiles
at once, so a unit gets fewer parts than a link's module (twice the processors, at most 8; 16 from 16 processors, which
takes `sqlite3.c` from 2.15 s to 1.96 s for 3% more processor time, and is no slower beside 16 busy processes). The objects
of the parts are joined by one `ld -r` after their `objcopy` steps, which run side by side. Not on the other targets, with
the sanitizers or the profilers, or when the assembly is kept (`-S`); when a part does not compile, the unit is compiled
whole.

The splitter measures a function without the `(loc ...)` statements of `-g`, for the cuts and for the decision to cut at
all: the code must be the same with and without `-g` (`tests/pathb-debug/run.sh` failed on two programs while it was
measured with them).

`sqlite3.c` (30 MB of IR after the passes) spends 1.5 s in the front end, about 40 s in the IR passes and 97 s in the
SSA stage and QBE on one processor; in parts that last stage is about 25 s. The two units of SQLite's shell compile in
95 s instead of 175 s, with the same symbols, the same output for the workload, and a `.text` 0.13% larger.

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

`nfcc` with the gcc backend compiles the C with gcc itself, so there the option is simply gcc's: a compile gets `-flto`
(`-ffat-lto-objects` unless `-fno-fat-lto-objects` was given), a link `-flto=auto`, and `-fno-lto` at a link gcc's
`-fno-lto`. They are added to the command as it runs (`NfccEffects#gcc_lto`), since the option loop keeps the harmless
`-f` options away from gcc.

`tests/multi-tu` (`main.cpp a.cpp b.cpp c.cpp`), gcc backend: `.text` 182,792 B plain, 180,976 B with `-flto`;
`tests/multi-tu/run.sh` passes with `NFCXX_LTO=1 NFCXX_BACKEND=gcc`.

## The cache of the merged module (`NFCXX_LTO_CACHE=DIR`)

Three things are kept, each under the hash of all it is made from (the code options, the tools, the environment variables
that change code):

- the object of the whole module, by the module's text: a link whose inputs did not change;
- each part's facts for the nothrow exchange, by the part's IR;
- each part's object, by its IR and by the names in it that the exchange found cannot throw.

The merge and the IR passes run again after any change; the parts whose IR comes out the same are not compiled again. A
link from the cache gives the same binary as one without it (compared on Lua). The directory is never cleaned.

| link | empty cache | nothing changed | one unit changed |
| --- | ---: | ---: | ---: |
| Lua | 6.7 s | 1.0 s | 3.5 s (11 of 12 parts from the cache) |
| SQLite and its shell | 31 s | 2.2 s | 18 s (8 of 12 parts) |

The change was a constant in a function of `lstrlib.c`, and a string in `shell.c`. A large unit's plain compile, which is cut
into parts too, uses the cache when the variable is set.

## A link that fails

When the trial link fails, an input that does not exist, or objects that do not link as they are, end the step at once: the
real link reports the reason. (A link of SQLite with a misspelled object compiled for a minute before it said so.) With a
slim object in the link only the missing input is looked for: a slim stub refers to names whose uses the compile may drop.

## Thin (`-flto=thin`)

The merge makes one module of the program, so every link compiles all of it, and its inliner has one growth budget for all
of it. `-flto=thin` (`NFCXX_LTO_MODE=thin`, set by the drivers) keeps the units apart:

1. `scripts/pathb-lto-thin.rb` reads the units' IR. For each unit it finds the functions that the unit calls and another
   unit defines, and gives the unit a copy of each that is small (up to 4,000 bytes of IR text, smallest first, up to half
   the unit's own size or 64 KiB). A copy brings what it names: a COMDAT function or object of its unit is copied too, a
   string gets a copy, an internal function or object of its unit becomes external there under a name of its own
   (`NAME.ltoK`), and an aggregate layout the importing unit lacks is copied. A function that does not fit these rules is
   not imported, nor one that is `noinline`, a constructor, or has an inline asm block.
2. A definition that neither the rest of the link nor another unit names becomes internal to its unit (the same list of
   names as the merge's "Internal definitions").
3. Each unit is compiled by itself, `pathb-cc.rb --lto-ir=UNIT`, the compiles side by side. The inliner
   (`--drop-imported`, in both forms of the pass) first does the unit's own calls, every tier of them, and then the calls of the
   imported copies with what is left of the unit's growth budget; the copies do not count as the unit's size, and nothing
   is inlined into them. After the inliner the copy of a strong definition goes: a call that stayed is a call of the other
   unit's function, as before the import. (In one phase the small imported functions went first and used the budget up:
   Lua's `auxsort` took twenty copies of `lua_geti` and `lua_seti` and not its own `sort_comp`.)
4. `ld -r` joins the objects, and the names of step 1 are made local again.

`NFCXX_LTO_CACHE=DIR` keeps each unit's object under the hash of its module (the unit with its copies), the code options
and the tools. A link after a change then compiles the unit that changed and the units that have a copy of something of
it; the others come from the cache. When the import step or a unit's compile fails, the units are merged as without thin.

What thin does not do: nothing crosses a unit except by a copy, so a function that is too large to import is not inlined
across units, and a definition another unit names is not internal.

## Large callers

Measuring thin on Lua showed that the earlier gains of `-flto` on Lua's benchmarks were not from the link. The merged
module's shared budget left `luaV_execute`, the interpreter's loop, with fewer inlined bodies than its unit compiled alone
(111,829 B against 138,278 B), and the loop was faster for it. The back end allocates registers a function at a time; in
a function that large, each copied body adds values that live across the dispatch and compete for them.

So the inliner has a rule for it, in every compile: a caller over 6,000 IR nodes (its own size plus what it has taken in)
takes only tiny callees (`--max-tiny`) and those that must be inlined (`pathb-ir-opt.rb --big-caller=N`, set by
`pathb-cc.rb`; `NFCXX_INLINE_BIG_CALLER=0` turns it off). Two of the 356 units of `tests/pathb-ir` have such a caller.
Plain `-O2` builds, before and after, best of five:

| | before | with the rule |
| --- | ---: | ---: |
| Lua `.text` | 546,130 B | 498,757 B (-8.7%) |
| Lua `luaV_execute` | 138,278 B | 86,068 B |
| Lua `fib(34)` | 2,444 ms | 1,810 ms (-26%) |
| Lua Mandelbrot in floats | 8,620 ms | 7,760 ms (-10%) |
| Lua `table.sort` | 1,980 ms | 1,910 ms (-3%) |
| Lua `string.format`, `gmatch`, `gsub` | 638 ms | 606 ms (-5%) |
| SQLite `.text` | 2,501,051 B | 2,400,107 B (-4.0%) |
| SQLite workload | 1,736 ms | 1,532 ms (-10%) |
| compile of `sqlite3.c` | 51 to 56 s | 39.6 s |
| compile of `shell.c` | 19.5 s | 9.6 s |

(The hash-table benchmark varies by a fifth between runs on this machine and shows no difference.)

With the rule in every build, what the link itself gives on these two programs (same machine, best of five):

| | plain | `-flto` | `-flto=thin` |
| --- | ---: | ---: | ---: |
| Lua link | 0.2 s | 10.5 s | 7.0 s (0.6 s from the cache) |
| Lua `.text` | 498,757 B | 505,100 B (+1.3%) | 549,526 B (+10%) |
| Lua `fib(34)` | 1,800 ms | 1,810 ms | 1,810 ms |
| Lua Mandelbrot in floats | 7,700 ms | 7,750 ms | 7,760 ms |
| Lua `table.sort` | 1,905 ms | 2,235 ms (+17%) | 1,870 ms |
| Lua `string.format`, `gmatch`, `gsub` | 605 ms | 605 ms | 595 ms |
| SQLite link | 0.2 s | 45 s | 39 to 44 s (2.6 s from the cache) |
| SQLite `.text` | 2,400,107 B | 2,325,931 B (-3.1%) | 2,392,187 B (-0.3%) |
| SQLite workload | 1,590 ms | 1,565 ms (-2%) | 1,575 ms (-1%) |

The `-flto` column is from before the unit budgets of the next section.

So on these two programs the link now gives smaller code for SQLite (the definitions made internal) and no speed that
repeats: the -10% and -15% of the table in "Lua and SQLite" below were the large callers, which the plain build has now
too. `table.sort` was still slower in the merged module, for the reason given there (the module's one budget); thin, with
a budget for each unit and the unit's own calls first, is as fast as the plain build. Thin's Lua is a tenth larger: its
units take copies of the small interface functions they call, which the plain build calls.

### A budget for each unit in the merged module

The merged module now does what thin does. `pathb-lto-merge.rb --units=FILE` writes which unit each function came from, and
the inliner (`--unit-budgets=FILE`) gives each unit the growth budget of its own functions and does the calls inside a unit
first, every tier, then those between units. `NFCXX_LTO_UNIT_BUDGETS=0` goes back to the module's one budget. This was tried
before the rule for large callers and was slower then. Now (one session, best of three to five; the machine was noisier than for the
table above, so compare inside a row):

| | plain | one budget | unit budgets | thin |
| --- | ---: | ---: | ---: | ---: |
| Lua link | | 8.0 s | 7.4 s | 7.0 s |
| Lua `.text` | 498,757 B | 505,100 B | 527,474 B | 549,526 B |
| Lua `table.sort` | 2,250 ms | 2,632 ms | 2,196 ms | 2,143 ms |
| Lua `fib(34)` | 2,045 ms | 2,090 ms | 2,185 ms | 2,110 ms |
| Lua hash table | 1,578 ms | 1,632 ms | 1,715 ms | 1,630 ms |
| Lua `string.format`, `gmatch`, `gsub` | 613 ms | 615 ms | 628 ms | 565 ms |
| Lua Mandelbrot in floats | 5,436 ms | 5,578 ms | 5,771 ms | 5,478 ms |

The sort's loss is gone, for 4% more code than with one budget; the other rows are 2 to 5% slower than with one budget, which
is about what the runs vary by here. SQLite: 2,340,659 B against 2,325,931 B, the workload the same.

An inline function of a header is in several units, and the merge keeps one copy. It counts as each of those units' own: the
file has `0,2<tab>NAME` for it, a call of it is a call inside the unit in all of them, and its size is a part of each one's. At
first it went to the first unit that had it, so in every other unit the calls of small header functions came last, after the
budget was used. That was why tinyxml2 ran slower with `-flto` than without. Instructions executed (callgrind, a smaller input
of the benchmark under "C++ programs"; the times on this machine vary by more than the difference):

| | instructions | `.text` |
| --- | ---: | ---: |
| plain | 305.9 M | 86,621 B |
| `-flto`, each header function in one unit | 316.1 M | 66,400 B |
| `-flto`, header functions in every unit that has them | 294.8 M | 64,892 B |
| `-flto=thin` | 296.6 M | |

## Constant parameters

`scripts/pathb-lto-constparam.rb`, at the end of the merge and of thin's import step: an internal function whose name stands
nowhere but in direct calls is called from nowhere else. Where all of them pass the same constant for a parameter, the store of
the parameter into its slot at the entry stores the constant, and the back end folds the rest. The signature and the calls
stay. A function whose address is taken, that is `(used)`, variadic or in a module with an inline asm block is left alone.
`NFCXX_LTO_CONST_PARAMS=0` turns it off.

Lua has 25 such parameters and SQLite 32. The code is hardly smaller (984 B of Lua's, about 1,000 B of SQLite's), but Lua's
`table.sort` runs 7% faster, in each of two sessions. The likely reason is `lua_geti`, which the sort calls for each element
and to which every call in the program passes the stack index 1. `fib` and the SQLite workload do not change beyond the noise.

## Virtual calls

`scripts/pathb-lto-devirt.rb`, at the end of the merge, before the constant parameters (and in thin, below). The module's vtables say which function
each class has in each slot and its typeinfos which class derives from which (with the offsets, so multiple and virtual
bases and their thunks are followed too). Where every class of the module that the object of a call can be has the same
function in the slot, the call becomes

    if (the function loaded from the vtable == that function) call it directly; else call what was loaded

and the inliner takes the direct call. The test is what makes this sound: a class the link does not see (a plugin that
`dlopen` loads, a library, a unit left out of the merge) takes the other arm. Without the test the program would have to be
closed, which a link cannot know; clang asks the user for it (`-fwhole-program-vtables`). Only targets of up to 1,500 bytes of
IR text are taken, about what the inliner inlines: a test before a call that stays a call gains nothing (with 4,000 bytes
tinyxml2 had 19 such calls, 2.3% more code and the same speed; now 5 calls and 0.5%). `NFCXX_LTO_DEVIRT=0` turns it off.

| | without | with |
| --- | ---: | ---: |
| a loop of 400,000,000 virtual calls of a one-line function in another unit | 723 ms | 442 ms (-39%) |
| tinyxml2: parse, visit and print a 60,000 element document, 12 times | 2,537 ms | 2,552 ms |

Thin does the same with the classes of all units, before it chooses the imports, so that the target is imported like any small
function that the unit calls. An inline target must be among the imports: in its own unit it may go with the vtable that names
it. Where the import does not fit, the call stays as it was. The loop's code is the same as with `-flto`.

So it pays where a small virtual function is called in a hot loop, and tinyxml2 is not such a program.

## C++ programs

`tests/realworld` builds tinyxml2 (2 units), {fmt} (the program and the two library sources), nlohmann/json (2 units) and
doctest (2 units) with `-flto` and `-flto=thin`. They showed that no unit that includes `<iostream>` had ever been merged:
libstdc++ has a file-scope `asm(".globl _ZSt21ios_base_library_initv")` there, a form the merge did not know. It is taken now
when it has nothing but such lines, and its names stay external; any other file-scope asm still leaves the unit out. The
splitter reads units the same way, so the code of a large unit with `<iostream>` is now generated in parts in a plain compile too.

| `.text` | plain | `-flto` | `-flto=thin` |
| --- | ---: | ---: | ---: |
| nlohmann/json, 2 units | 1,218,936 B | 811,907 B (-33%) | 1,221,312 B |
| tinyxml2 and a benchmark | 95,328 B | 73,428 B (-23%) | 78,094 B (-18%) |

The tinyxml2 benchmark was 4 to 5% slower with `-flto` than the plain build; "A budget for each unit in the merged module" above
has the reason and the fix.

## Debug lines of inlined code

With `-g` the IR carries `(loc "FILE" LINE)` statements, and they survive the inliner. QBE's `dbgfile` is a directive
between functions and its `dbgloc` has a line and a column, so a function had one file and the emitter dropped the
locations of any other: code inlined from a header, or from another unit of a link-time module, had no line.

Now such a location is written `dbgloc LINE, COLUMN` with the file in the column (`DBG_FILE_BASE` plus the file's number
in `Qbe.dbg_files`, `Fn#asan_dbgloc` of `scripts/pathb-ssa-qbe.rb`). QBE carries the column to the assembly untouched, and
the build's pass over that assembly (`dbg_file_locs` of `scripts/pathb-ssa-build`) turns `.loc OWN LINE COLUMN` into
`.loc FILE LINE`, numbers the files QBE did not (it numbers those that are some function's own) and moves every `.file`
to the top, since a copy of a file's code may come before the first function of that file. The fork of QBE is unchanged.

`twice()` of `tests/lto/src/c2.c`, inlined into `main` of `c1.c` and gone as a function, has its lines in the program's
table, and `break c2.c:10` in gdb stops in `main`. Not with `--asan`, whose report reads the function's own file. The code
is the same with and without `-g` (`tests/pathb-debug/run.sh`), and `tests/profile-ir` and `tests/nfcgrind` pass.

## Windows x64

`pathb-cc.rb --target=mingw64 --lto` (or `NFCXX_LTO=1`) stores the IR in a COFF object, in the same section with the same
bytes, and `scripts/pathb-lto.rb` takes a link by MinGW-w64's `x86_64-w64-mingw32-g++`, `-gcc` or `-ld`. There is no nfcxx
driver for this target, so the script runs the link itself with `--run`:

```sh
scripts/pathb-cc.rb --target=mingw64 --lto -c a.cpp -o a.o     # and b.cpp
scripts/pathb-lto.rb --run -- x86_64-w64-mingw32-g++ a.o b.o -static -o prog.exe
```

`NFCXX_LTO_MODE=thin` is thin there. The merge, the passes and the exception to a link that fails are the same as on Linux.
What differs:

- **The section** is padded with zero bytes to a multiple of 4, which the reader skips between two units.
- **The parts are not joined by `ld -r`.** MinGW's sorts `.pdata`, the unwinder's table of functions, by addresses that are
  still relative to each part, so the entries of two parts mix and no longer match their relocations: the first exception ends
  the program. It also resolves weak externals between the parts wrongly. The parts go into an archive instead, which the link
  takes with `--whole-archive`.
- **Internal names that cross a cut** therefore stay global, and get a name of their own (`X.ltoN.p`). So do the cells that the
  linker keeps one of by name, `.refptr.X` and `__emutls_v.X`: without that, another file's variable `X` could be read instead.
- **A DLL** exports every global name unless told which, so its module is merged and compiled in one piece, in thin mode too.
  Its export table is read from the trial link. With a `.def` file, whose export can have another name than the symbol,
  nothing is made internal.
- **Slim objects** (`--lto-slim`; "Slim objects" below) have an inline definition in a COMDAT section of its own, under the name
  that g++ uses, a thread-local `X` as `__emutls_v.X`, and an undefined symbol as a word of data with its address, which a
  DLL's variable can fill. For Lua's 33 units (4 cores) the compile takes 2.9 s, not 5.7 s, and the objects have 927 KB, not
  1,565 KB (709 KB without `--lto`). The link takes the same time (8.3 s) and gives the same program.

Lua (33 units, linked with `-static`) runs in all three modes. `tests/pathb-windows/run.sh --lto=full|parts|thin|slim` runs the
corpora, each program merged with one more unit, and `tests/pathb-windows/lto.sh` has DLLs, archives and names that clash.
All of it ran under Wine, not on Windows.

## arm64 Linux

The same as x86-64 Linux, on an arm64 host: the sections, the link step, the parts and a large unit's plain compile in parts. Only
the slim object's undefined symbols are written with other instructions (`:got:`, and `:gottprel:` for a thread-local). `long double` calls
are opt-in there (`NFCXX_LONG_DOUBLE_ABI=aarch64`, [pathb-longdouble.md](pathb-longdouble.md)): the front end reads the switch, so the
compile needs it and the link does not. Test: `tests/lto/run.sh`, also in the arm64 job of `ci.yml`.

`tools/qbe-as` (11 C++ units, `-O2`, 8 cores of an Apple `container`). The three programs write the same object for the same input:

| | plain | `-flto` | `-flto=thin` |
| --- | ---: | ---: | ---: |
| `.text` | 1,125,140 B | 973,148 B | 1,115,652 B |
| the program's file | 1,887,536 B | 1,515,792 B | 1,783,944 B |
| link | 0.1 s | 32.0 s | 7.6 s |
| run, 36 KB of assembly (median of 31) | 1.32 ms | 1.29 ms | 1.35 ms |

On a Mac, Apple's `container` runs it (Ubuntu 24.04; mount the checkout read-only and build in a copy, for `build/` is the host's).

## macOS

`nfcxx -flto` and `nfcc -flto` on arm64 macOS: the same options, merge, passes, thin mode, slim objects and cache, with Apple's
tools only (Xcode's command line tools; no GNU binutils and no llvm-objcopy). What differs:

- **The section** is `__LLVM,__nfcxx_lto` (`__nfcxx_lto_vh` for the vector helpers). ld drops that segment from every program and
  library, as it drops an `SHF_EXCLUDE` section on ELF. It is written with the unit's assembly (`.incbin`), as there is no
  objcopy. `ld -r` of two or more objects drops it too, so a joined object is linked as it is, without a merge, and one of slim
  objects fails by `___nfcxx_slim_object_link_with_flto`.
- **The trial link** asks for a map only. It names every library and object, and the archive members that were taken; ld's `-t`
  names all members, taken or not. Archives are Apple's: a long member name is in the member's data (`#1/N`).
- **What a program exports.** On macOS a program exports every external symbol it has, so its export list says nothing about what
  is wanted. As with Apple's own `-flto`, only `-rdynamic` (`-export_dynamic`) or an export list (`-exported_symbols_list`, ...)
  keeps them. A program whose plugins look its functions up needs one of these, as on Linux. `-shared` keeps the library's
  interface, less what an export list leaves out.
- **What stays external otherwise**: every name of the link's other files, the SDK's `.tbd` files included. So a program's
  `operator new` stays, which dyld also gives the C++ library. `main` stays by rule: only the linker names it.
- **Linker options** that name symbols (`-u`, `-e`, `-alias`, `-order_file`, ...) or that are not known turn that step off. An archive
  that `-force_load` names stays whole.
- **The parts are not joined by `ld -r`**, as for Windows: the objects go into an archive that the link takes with `-force_load`.
  An internal name that crosses a cut is renamed in the IR (`X.ltoN.p`) and is a hidden symbol (`.private_extern`), which ld makes
  local in the program.
- **Slim objects** have an undefined symbol as a word of data with its address, and a thread-local one as code that loads its
  descriptor. The entry thunk of an inline `long double` function counts only when something reaches it.
- **A large unit's plain compile** is not cut into parts here (Linux only), the module of a link is.
- **`-g`**: a line table alone gives ld no debug map, so a program has no lines with or without `-flto`.

Two things of Path B's plain macOS objects had to change first, because the link step begins with a link of the objects as
they are:

- **`.subsections_via_symbols`** was missing (`scripts/pathb-ssa-build`). Without it ld takes an object's section as one piece. A
  static variable of an inline function in two units was a duplicate symbol, so was a strong definition next to a weak one, and
  `ld -r` mixed up the exception tables (a crash or `terminate()` at the first throw). `-dead_strip` can now drop a single function;
  one with `__attribute__((used))` gets `.no_dead_strip`.
- **`extern __thread`** variables were read through the GOT, which has the address of the variable's descriptor. Reads gave
  garbage. They go through the descriptor now. A module in parts, and thin, make that case of every thread-local in another part.

Not done: `extern thread_local` in C++ still does not link when the variable's unit has no dynamic initializer (`_ZTH...` is a weak
reference that ld wants defined), with or without `-flto`. x86-64 macOS.

`tools/qbe-as` (11 C++ units, `-O2`, 10 cores; linked with a definition of `stat$INODE64`, the x86-64 name that the front end gives
`stat` here):

| | plain | `-flto` | `-flto=thin` |
| --- | ---: | ---: | ---: |
| `__text` | 1,129,656 B | 1,190,428 B | 1,127,560 B |
| the program's file | 2,332,328 B | 1,792,600 B | 2,002,664 B |
| link | 0.4 s | 12.1 s | 10.8 s |

The file is smaller mostly for the definitions made internal (11,205 with `-flto`). There is no speed to report: Path B's build
of this program aborts when it writes a Mach-O file (`write_macho`), without `-flto` too.

`tests/lto/macos.sh` has all of the above; `tests/lto/run.sh` runs it on a Mac.

## C-SKY

`nfcxx --target=csky -flto` (and `nfcc`; `-flto=thin`, `-fno-fat-lto-objects`) works as on Linux: the same section in an ELF32
object, the toolchain's own binutils (`CSKY_PREFIX`), the same merge and passes. What differs:

- **Pointers have 4 bytes**, so "Virtual calls" reads class tables of 4-byte words (the units' layout line says which).
- **A linker script** (`-T FILE`) can name a symbol in `ENTRY`, `KEEP` or an expression. Every word of the script that can be a
  name keeps its definition external. With a script that cannot be read, or that has an `INCLUDE`, nothing is made internal.
- **Unwind tables** are data in a program's image. C has none here, and neither has a merged module of C units only.
- **The inliner's limits** are those of a C-SKY compile, with `--max-tiny=8`: inlining for size.
- **Units for another CPU** or float ABI are other groups, as are units with other options.

Lua (33 units, `-Os`, 4 cores) on qemu-cskyv2, a script of calls, string formatting, sorting and matching:

| | text | data | instructions |
|---|---|---|---|
| nfcc | 275,214 | 5,032 | 140.4 M |
| nfcc `-flto` | 272,654 | 5,020 | 140.0 M |
| nfcc `-flto=thin` | 274,562 | 5,028 | 140.6 M |
| csky-elf-gcc | 217,230 | 1,816 | 39.8 M |

So `-flto` gains 0.9% of the code and no speed. The distance to gcc is not the link's: 136 M of the instructions are in
`luaV_execute`, where each bytecode copies dozens of stack slots to others (a 6 KB frame, 55 KB of code against gcc's 11 KB), with
a `switch` as with computed `goto`. The x86-64 code of that function has the same shape (76 KB, a 5.8 KB frame).

Since then (2026-12-24, "The dispatch of an interpreter loop" in docs/notes/pathb-computed-goto.md) the plain build has 240,770
bytes of text and runs the script in 52.4 M instructions: 2.7 times fewer, 1.32 times gcc's. `-flto` was not measured again.

`tests/csky/run.sh` with `CSKY_LTO=full|parts|thin|slim` runs the corpora, each program merged with one more unit, and
`tests/csky/lto.sh` has virtual calls, thread-locals, archives, linker scripts and slim objects.

## What is not done

- **Other targets.** The IR travels in a section of an ELF object for x86-64 or for the 32-bit x86 target, and the link
  step runs where a driver links with `cc`: the hosted links of nfcxx and nfcc and the `--freestanding` link. The 32-bit
  target has no driver link (its programs are free-standing, linked by `ld`), so there the step is run on the linker's
  own command, `scripts/pathb-lto.rb --dir=TMP -- ld -m elf_i386 -o prog rt.o a.o b.o`, which prints the command to run
  (`tests/lto/run.sh`); its objects are always fat. macOS, Windows x64 and C-SKY have sections above. Not done:
  x86-64 macOS. A compile for it stores no IR and says so only with `NFCXX_LTO_VERBOSE=1`.
- **`.cu` host units** store no IR: the host half of a CUDA unit is tied to its device image. The device half has its own
  step (`docs/notes/cuda-lto.md`).
- **Partitions of the IR passes.** The inliner and the other passes run on the whole module in one process; only the code
  generation after them is cut into parts ("Partitions" above). What that could give was measured, not built: see "The
  inliner: partitions, and what was done instead" below.
- **`-shared`.** A Path B link of a shared object merges its objects like a program's. A call of an exported function from
  another unit of the library may then be inlined, so a definition that interposes it at load time does not reach that
  call: what the inliner already does inside one unit.
- **Whole-program passes.** Nothing removes a result no caller reads, or an object that is only written. Of the internal
  objects left after the passes none is only written in Lua (of 53), and two are in SQLite's module (of 361, 6 stores), so
  that pass would do nothing there. The result of 4 of Lua's 389 internal functions with one is read by no call (19 calls),
  and of about 35 of SQLite's 1,027.
- **Thin on other back ends and shared objects.** Thin runs where the merge runs. With a linker option it does not
  know, nothing is made internal, as for the merge.

## Slim objects (`-fno-fat-lto-objects`)

The front end is about a tenth of a unit's compile (0.7 s of 7.3 s for `tools/qbe-as/parse.cpp`), and with `-flto` the rest
is done again at the link. `-fno-fat-lto-objects` (with `-flto`; `NFCXX_LTO_SLIM=1`, `pathb-cc.rb --lto-slim`) stops the
compile after the front end. The object is then written by `scripts/pathb-lto-stub.rb`:

- `.nfcxx.lto` as above, with `nfcxx-lto 1s` on its first line, and the vector helpers' section when the unit has any;
- the unit's symbols and no code: each external definition is a label of the right kind (function, object, thread-local
  object), global or weak, and each symbol the unit refers to and does not define is an undefined symbol (its address read
  through the GOT, in code that never runs), weak where the unit declares it weak. Only what an external definition reaches
  counts, as `--prune-unused` keeps it. The linker therefore answers the link step's questions (which archive members a
  link takes, which files name which symbols) as it would for the compiled object, and `nm` and `ar` work on it;
- an undefined reference to `__nfcxx_slim_object_link_with_flto`, which nothing defines: a link that does not take the
  link-time step fails by that name instead of giving a program of empty functions. The step defines it for its own trace.

At the link, a slim unit that joins a module is compiled with it. One that does not (no other unit with its options, a
unit the merge leaves out, a merged module that does not compile) is compiled alone, several at a time. When a slim
unit's IR does not compile, the link fails with the reason: there is no object to fall back to. That is the cost of the
option: a unit that Path B refuses in its back end is found at the link, where the driver no longer builds the program
again with gcc. `-ffat-lto-objects` is the default for a `-c` compile.

A command that compiles and links (`nfcxx -flto a.cpp b.cpp -o prog`, the same with nfcc) makes its temporary objects slim
without being asked, unless the command or the environment chose: nobody else sees them. There the cost above does not
apply. When the link cannot generate a temporary's code, nfcxx does what it does when a compile fails (the program is
built again with gcc, or the status ends the driver with `--backend=pathb`), and nfcc compiles the sources again as
ordinary objects, where a refused unit takes the per-file fallback, and links those.

Not slim, whatever the option: a compile that keeps its assembly (`-S`), and the units for which no IR is stored.

## Measurements (2026-12-22, x86-64 Linux, 4 cores)

`tools/qbe-as` (five C++ units, libstdc++ heavy), `-O2`. Every `-flto` program below is the same file, byte for byte, as
the one of its column built any other way, and all of them write the same object for a 480 KB assembly file.

| | plain | `-flto`, `NFCXX_LTO_INTERNALIZE=0` | `-flto` |
| --- | ---: | ---: | ---: |
| compile of the five units | 46 s | 46 s (the IR section adds about 80 KB per object) | 46 s |
| the same, `-fno-fat-lto-objects` | | 6 s | 6 s |
| link, Ruby 3.3 (no YJIT) | 0.3 s | 32 s | 47 s |
| link, Ruby 4.0 with YJIT | | 19 s | 30 s |
| `.text` of the program | 459,641 B | 389,281 B (-15.3%) | 379,805 B (-17.4%) |

The size drops because each COMDAT function is compiled once for the whole program and the pruning sees every unit. The
run time of this program on a small input does not change (8 to 9 ms either way). Two larger programs follow.

Internal definitions (4,148 here, 35 of them strong) make the link half as long again for 2.2% of the module's `.text`:
every function with one call is then inlined whatever its size, and the functions that take them in are long (147,000 IR
forms for the longest). Making only the 35 strong definitions internal was worse on both counts (larger than with none).
The step is on by default for the size, and `NFCXX_LTO_INTERNALIZE=0` is the faster link.

### Lua and SQLite (2026-12-23)

(Measured before the rule of "Large callers" above. Its table has the same programs with the rule, where most of the
difference between the plain build and `-flto` on Lua is gone: read the gains below as that of fewer bodies inlined into
`luaV_execute`, not as the link's.)

Two C programs built by `nfcc -O2` on Path B, same machine as above (4 processors, Ruby 3.3 without YJIT, the native
helper for the IR passes). Times are the best of five runs; every binary of a program prints the same output.

**Lua 5.4.9**, the stand-alone interpreter: 33 units (`build/poly-lua/src`, every `.c` but `ltests.c`, `onelua.c` and
`luac.c`), `-DLUA_USE_POSIX -DLUA_USE_DLOPEN`. All 33 units merge.

| | plain | `-flto` | `-flto`, `NFCXX_LTO_INTERNALIZE=0` |
| --- | ---: | ---: | ---: |
| compile of the 33 units (one after the other) | 22.5 s | 23.2 s fat, 8.2 s slim | |
| link | 0.2 s | 12.0 s (16.8 s with `NFCXX_LTO_PARTITIONS=0`) | 11.3 s |
| `.text` | 546,130 B | 521,784 B (-4.5%) | 555,140 B (+1.6%) |
| `fib(34)`, recursive calls | 2,465 ms | 2,193 ms (-11%) | 2,050 ms |
| a table of 50,000 string keys updated 3,000,000 times | 2,053 ms | 1,737 ms (-15%) | 1,822 ms |
| 300,000 `string.format`, `gmatch`, `gsub` | 621 ms | 590 ms (-5%) | 613 ms |
| a 700 x 700 Mandelbrot in floats | 8,936 ms | 8,500 ms (-5%) | 8,264 ms |
| `table.sort` of 3,000,000 integers | 2,004 ms | 2,375 ms (+19%) | 2,283 ms |

The sort is slower with `-flto`, and it repeats. In the plain build `sort_comp` is inlined into `auxsort` (2,264 B); in the
merged module it is a function of its own (`auxsort` 1,547 B, `sort_comp` 625 B). The inliner's growth budget is the
module's (`--max-growth=2.0`), and the merged module refuses 17,515 calls for it: the units that come first, and the many
new cross-unit candidates, use the budget that `ltablib.c` had to itself as a unit. It is not only the budget's size:
with `--max-growth=3.0` the sort is back at 2,010 ms, for a `.text` of 621,482 B (+14% over the plain build), and with
4.0 it is at 2,381 ms again. So what a merged module inlines is not always better than what its units inlined alone.

**SQLite 3.54.1**, the shell: `sqlite3.c` and `shell.c` (the amalgamation), `-DSQLITE_THREADSAFE=0
-DSQLITE_OMIT_LOAD_EXTENSION`. The workload fills an in-memory table with 400,000 rows, builds two indexes, and runs
aggregates, a range count, a group by, a self join, a `LIKE` scan, an update, a delete and an ordered limit.

| | plain | `-flto` | `-flto`, `NFCXX_LTO_INTERNALIZE=0` |
| --- | ---: | ---: | ---: |
| compile of the two units | 194 s | 185 s fat, 3.4 s slim | |
| link | 0.2 s | 99 s (143 s with `NFCXX_LTO_PARTITIONS=0`) | 98 s |
| `.text` | 2,497,707 B | 2,414,915 B (-3.3%) | 2,471,283 B (-1.1%) |
| the workload | 1,783 ms | 1,608 ms (-10%) | 1,802 ms (+1%) |

Here the gain is the internal definitions: with two units there is little to inline across, but most of SQLite's interface
is not used by the shell, and what stays is internal. And a build with slim objects is shorter than the plain build,
3.4 s + 97 s against 194 s: `sqlite3.c` is one unit, which a plain compile takes through the back end on one processor,
while the link generates the merged module's code in 12 parts.

For scale, gcc 13 at `-O2` on the same sources: Lua's `.text` is 261,559 B and the five benchmarks take 396, 1,055, 420,
767 and 1,394 ms; SQLite's `.text` is 1,406,962 B and the workload takes 846 ms (856 ms with gcc's `-flto`). The distance
to gcc is the back end's, not the link's: on the benchmarks that run in the interpreter's loop (`fib`, the Mandelbrot)
Path B is 6 and 11 times slower with or without `-flto`. (No longer: docs/notes/pathb-computed-goto.md has the later numbers.)

After the changes of "Compile and link time on these programs" below, on the same machine: the two units of SQLite compile
in 95 s (175 s), and its `-flto` link takes 65 s (99 s) with the same binary; Lua's units are too small to change (24.9 s,
and 11.3 s for the link).

The SQLite link found a bug that the small tests had not: a static function with `(noinline)` before its `(static)` was
read as external by the merge (fixed, with a fixture and `outside()` of `tests/lto/src/c2.c`).

### Compile and link time on these programs

Measured on SQLite, where a unit is large:

- **A large unit's code in parts** ("A large unit's compile, too" above): 175 s to 95 s for the two units.
- **The native helper for a merged module by the memory at hand.** Its cap was 16 MiB of IR; SQLite's merged module is
  29 MB, where the helper takes 24 s against CRuby's 46 s, at 2.3 GB against 730 MB. It is now used while about 120 bytes
  for a byte of IR is within a quarter of `MemAvailable` (`lto_helper_max` in `scripts/pathb-cc.rb`;
  `NFCXX_IR_OPT_MRBBC_LTO_MAX` sets it). The link: 92 s to 65 s.
- **The IR passes on C.** `--strip-leaf-eh` computed the module's throwing functions and walked every function's calls
  before it looked for an EH frame, which a C function never has: now only a function with a frame is looked at, and a
  module without one skips the pass. `--hoist-pure` leaves a function that calls no pure function as it is, without its
  state and its rewrite. 42.6 s to 38.2 s of CPU on `sqlite3.c`, the same IR and report.

A second round, on which runner does the work (`ir_opt_cmd` and `ssa_build_status` in `scripts/pathb-cc.rb`), with no
change to what is written: the object of `sqlite3.c` is the same from each.

- **The IR passes of a large unit.** The native helper (the mrbbc build of `pathb-ir-opt.rb`) was used up to 2.5 MiB of
  IR, from a measurement that had it slower than CRuby past that. It now takes about half CRuby's time on a large unit
  (20 MB of IR: 21 s against 41 to 44 s), for three to four times the memory, so without YJIT a unit goes to it while
  120 bytes for a byte of its IR is within a sixth of `MemAvailable` (`NFCXX_IR_OPT_MRBBC_MAX` sets the size instead).
  Past that, from 4 MiB, the passes run under `scripts/pathb-ir-opt-par.rb`, whose forked workers do the walks of the
  pruning and of the inliner's facts (32 to 36 s on the same unit; `NFCXX_IR_OPT_JOBS=1` for one process). A whole
  compile of `sqlite3.c`: 74 s with CRuby's passes, 68 s with the forked runner, 57 to 61 s with the helper.
- **The parts' SSA stage.** A part is a few MB of IR, above the 1 MiB up to which `pathb-ssa-build` ran as its native
  helper. The helper takes a third less time there without YJIT (a 3.7 MB part: 6.4 s against 9.8 s, 290 MB), so a part
  goes to it while its memory is within a sixteenth of what is free (up to 16 parts run at once).

With both, on the same machine: `sqlite3.c` compiles in 51 to 56 s and `shell.c` in 19.5 s (72 s and 26 s before this
round, 175 s for the two at the start), and the `-flto` link takes 62 s. What bounds the parts is their total work on 4
processors (about 100 s of CPU in CRuby for `sqlite3.c`, the e-graph pass more than half of it), not one function.

### Where the link's time went

The first version of this link took 159 s on this machine (58 s with no internal definitions). Profiles (the wall time of
each pass, then `stackprof` in wall mode on `scripts/pathb-ir-opt.rb`) gave, in the order they were fixed:

| Found | Change | IR passes on the module with internal definitions |
| --- | --- | ---: |
| 73% of the passes in `--hoist-pure`'s analysis: its sets of written and read roots were Arrays joined with `\|` at every store and load, quadratic in a long function | Hashes, in the order of first insertion | 98 s to 52 s |
| its per-function fixed point swept every form each round, registers first and stores after, 24 rounds for the longest function | a round reads only the lets and the statements that move an address, both in one sweep after the first round | to 40 s |
| the analysis computed a state and a summary for every function, though a summary's readers use only its opaque flag unless that is false, and most functions are opaque by a call outside the module | an opaque function has its summary at once, with no state; the others compute their own roots once and are computed again only when a callee's summary changed (`hp_summaries`) | hoist-pure 12 s to 3 s |
| the passes after the inliner ran on the callees it had copied into every caller (2,319 of 3,999 functions) | they are pruned before those passes too | |
| three prunes walked every function for its names; the inliner walked each rewritten function for its largest id | names kept while a function is the same object; the id taken from the ids given out | to 25 s |
| CRuby interprets all of it | YJIT where the Ruby has it (`RubyVM::YJIT.enable`, CRuby only) | 25 s to 12 s |

(The first four rows were measured before the machine was replaced by a slower one and are scaled to it by the 1.5 that
the unchanged script lost.) What is left in the passes is the inliner (about 60%: copying callees, and a walk of each
function it visits per round), with no single hot spot. The passes write the same IR as before, byte for byte, for the two
link-time modules and for the 356 IR files of `tests/pathb-ir`, `tests/pathb-ir-opt` and `tests/mruby/pathb-edge` under
three sets of options. These changes are in every Path B compile, not only in a link.

### The inliner: partitions, and what was done instead

After the changes above the inliner is about 60% of the passes. It is serial by construction: a caller reads its callees
as the callers before it left them in the same round, and the growth budget and the counter that names the copies' slots
are the module's. Counted on the module with internal definitions (7,710 visits of a function, 10.3 s in `rewrite` with
its copies): 1,606 visits, 3.7 s, call a function that was changed earlier in the same round, and 6.5 s do not. Only
those 6.5 s could run on other processors with the output unchanged, each result checked against what the serial order
would have read and the slot names renumbered: at most 4.9 s less on 4 processors before the cost of sending the
rewritten functions back from the workers. Not built.

What was built is less walking (`scripts/pathb-ir-opt.rb`, `rewrite` and `inline_pass`):

- `rewrite` no longer looks inside a statement that can hold no statement (`let`, `eval`, `store`, `slot`, ...: a call
  statement is a `let` or an `eval` itself), which is where most of a function's nodes are.
- The facts of a rewritten function that the next round reads (its node count, its cost, its references to functions)
  are kept from the pieces that changed (the copies, the hoisted slots, the exception forms that `eh_write_back` takes
  out and puts in) and one walk of each copy (`piece_facts`), instead of three walks of the whole function per round.

The passes go from 24.9 s to 19.9 s of CPU on that module (27.0 s to 22.9 s before the three walks became one, and
21.5 s to 18.3 s on the module without internal definitions), with the same IR and the same `--report`.
`PATHB_IR_OPT_CHECK=1` makes `inline_pass` compare every kept fact with a walk; it finds no difference on the two modules
or on the 356 IR files of the test suites under three sets of options, and the native helper and
`scripts/pathb-ir-opt-par.rb` write the same IR.

Outside the passes: the SSA stage of the merged module shares its e-graph pass out among forked workers
(`scripts/pathb-ssa-parallel.rb`, `NFCXX_SSA_JOBS`; 13 s to 10.5 s, the same assembly), and the merge runs once, not
twice, when every unit joins. A unit's compile stays serial: a build runs many of them at once.

Where the Ruby has no YJIT, the IR passes of the merged module run as their native helper (the mrbbc build of
`scripts/pathb-ir-opt.rb`, when it is built and fresh), for a module of up to 16 MiB of IR
(`NFCXX_IR_OPT_MRBBC_LTO_MAX`): 16 s against 27 s under CRuby 3.3 on this module and 15 s under YJIT, the same IR, at
1.2 GB of memory against 280 MB. That takes about 12 s off the link of the table's Ruby 3.3 row (measured later, on a
busier machine: 44 to 49 s against 56 to 63 s).

`tests/multi-tu` (`main.cpp a.cpp b.cpp c.cpp`): `.text` 74,529 B plain, 61,946 B with `-flto`; `tests/multi-tu/run.sh` passes
with `NFCXX_LTO=1` in the environment.
