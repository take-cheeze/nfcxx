# The Path B IR as flat arrays

`scripts/pathb-ir-flat.rb` holds each top-level form of the IR as two parallel Arrays instead of nested Arrays of Strings. It has the
passes of `scripts/pathb-ir-opt.rb` that `scripts/pathb-cc.rb` runs on every unit (`--prune-unused --strip-leaf-eh --inline
--hoist-pure --shrink-eh-frames`) on that layout, with the same output byte for byte. The driver runs it, and `pathb-ir-opt.rb` for
what it does not take.

## Layout

One entry per node, in the order of the text:

- `op[i]`: a form's head, or an atom. A word of the IR (`load`, `int`, `volatile`) is a Symbol; a register `%N` is the Integer
  `-(N + 1)`; a quoted name or a number is the index of its text in `names`. A form with no head has nil.
- `span[i]`: for a form, the number of its nodes, so `i + span[i]` is what follows it; for an atom, 0.

A walk is a loop over indexes with no recursion. Words are Symbols because passes test them against literals, which mrbbc compiles
to one compare (CASE_LIT in `mrbbc-pathb.md`). Program names are Integers because passes use them as keys: a table by name is an
Array, not a Hash. The spans are relative, so a run of whole forms is copied as it is.

## Unused definitions are not read

A unit that uses a header-only library is a few functions that are used among thousands of inline ones that are not:
scept:re's benchmark (`realworld.md`) is 11.6 MB of IR with 3,675 functions, of which `--prune-unused` keeps 42 and 3.0 MB.
Making atoms and forms of all of it first was 70 % of this script's time under CRuby. With `--prune-unused`,
`FlatPrefilter` now leaves the text of those definitions out before the module is read. It works on the text as
`be/nfcxx_ir.c` lays it out (a form of the module starts a line; what is in it is on that line or on indented ones) and
keeps at least what `FlatPrune` keeps, which still runs: a name is used wherever a kept form has it in quotes, a definition
is a root unless one of its own children is `(static ...)` or `(weak)` and nothing in it says `constructor`, `destructor`,
`thread`, `used` or a weak attribute, a vtable is a root as in `vtable_root?`, and what an x87 thunk names stays. A text in
another layout (a word or a child that starts a line, a quote that is not closed, parentheses that do not match) is read
whole. `NFCXX_IR_FLAT_PREFILTER=0` turns it off; the output is the same bytes either way (`tests/pathb-ir-flat/run.sh`, and
364 programs of `tests/cases`, `tests/pathb-qbe/cases` and `tests/c` compared by hand).

Measured 2026-12-30 on that unit, the passes alone: CRuby 3.3 1.56 s to 0.73 s, the compiled helper 0.40 s to 0.30 s. The whole
compile at `-O2`: 3.04 s to 2.33 s with this script under CRuby, 2.06 s to 2.03 s with the compiled helpers (clang 18: 1.51 s);
the front end is then half of it (1.0 s, 10 % of that printing the IR).

## The inliner

The decisions, their order and the numbers of the copies are those of `inline_pass`, whose comments give the reasons. What differs
is the work around them:

- A callee is made into a template once: its registers are numbered from 0, and its parameters, slots and labels are codes. A copy is
  one loop over the template, where `subst` built each form again and looked each atom up in a Hash.
- A function keeps the list of its calls of the module's functions. A round visits those, not the function's statements.
- A caller is written once per visit: the pieces between its expanded calls are copied whole, and then the spans of the forms around
  the calls are corrected.
- The number of references to each function is one Array, changed by each copy, not a sum over the module in each round.

## The other passes

`--strip-leaf-eh` and `--shrink-eh-frames` are one walk over a function that has an EH frame, and nothing for one that has none.
`--hoist-pure` keeps the order of visits of `hp_state`: a register that has no roots yet is read as unknown memory, and a slot keeps
what was once put in it, so another order can give another answer. Its roots are Integers.

## Functions that are the same

`--merge-functions` is only here, after the first prune. An inline function, a template's instance or a static function that differs
from another in nothing but the types its pointers point to gets no calls of its own: they go to the other one, and the next prune
drops it. The IR has offsets and sizes as numbers and the type of each load and store, so a pointee's type is a label. A merge can make
the callers the same, so they are compared again, until nothing changes. Equal string literals of inline functions
(`_ZZ...Es`) are made one first: libstdc++'s `vector::_M_realloc_insert` has one in each instance.

- Only direct calls change. A function whose address is taken keeps it, so different functions have different addresses.
- A `(weak attr)` function and one of external linkage stay: another object can replace or call them.
- Function types and `volatile` in a pointer's type are compared.
- With `-g` too: `(loc ...)` forms are not compared, so the code is the same as without it (`tests/pathb-debug/run.sh`), and a merged
  function has the lines of the one that stays.
- Not with `--profile`, `--asan` or `--safe-pointers` (`pathb-cc.rb`), as they show a function's name.
  `NFCXX_MERGE_FUNCTIONS=0` turns it off.

`nfcast_nodes.cpp` has 234 node classes from four templates, and `Proto::make` had one copy of the growth of a vector for each:

| | IR after the passes | Code | Whole compile |
| --- | ---: | ---: | ---: |
| before | 55.8 MB | 1,046 KB | 31.9 s |
| a cast to `Node*` in `Proto::make` | 30.1 MB | 762 KB | 20.8 s |
| `--merge-functions` | 20.6 MB | 630 KB | 18.0 s |
| both | 20.8 MB | 632 KB | 17.1 s |

## Parts

With `--parts=N --prefix=PATH` the output is the parts of a large unit (`pathb-lto.md`, "Partitions"), the files that
`pathb-lto-split.rb` makes of the module's text; `PATH.count` is their number. A module that is not cut goes to standard output
as before, with no `PATH.count`. Seconds, for the default 8 parts on 4 processors:

| | Passes | Splitter | Passes with `--parts` | Whole compile before | after |
| --- | ---: | ---: | ---: | ---: | ---: |
| `nfcast_nodes.cpp` | 2.3 | 0.84 | 2.5 | 6.9 | 6.1 |
| `sqlite3.c` | 3.0 | 1.0 | 3.5 | 14.8 | 14.1 |

(The whole compiles also have the parts' `pathb-cc` as its compiled helper: 5 ms to start for each part instead of 70.)

With `--jobs=N` too, N processes write the parts: each is a copy of the one that ran the passes (`fork`), so nothing is sent
between them, and the files are the same. `pathb-cc.rb` gives it the number of processors (`NFCXX_LTO_JOBS`). On `sqlite3.c`
with 32 processors the text of the 8 parts took 0.47 s of the passes' 1.5 s, and takes 0.27 s; what is left of it is one
process's work, the sizes of the functions and the names each part uses.

## Lanes

The compiled helper has worker threads (`ThreadRactor`, `mrbbc-thread-ractor.md`; x86-64 Linux, where it is built with 8-byte
values), and with `--jobs=N` it does five things by up to 8 lanes (`FlatLanes`), each a thread that reads this process's
objects and whose results the process takes over without a copy:

- **Leaving out what is unused** (`FlatPrefilter`). The text is cut as for reading, and each lane finds the chunks of its
  piece, the name each defines and whether it is a root. The search from the roots is one thread's, a round at a time: its
  rounds are too short for a lane to pay.
- **Reading.** The text is cut at the starts of lines that begin a form, and each lane reads its piece with a table of names
  of its own, so no lane waits for another. The tables are then joined lane by lane in the text's order, which is the order
  one reader meets the names in, and each lane's atoms get the numbers one reader gives them: the forms are the same,
  number for number. A piece that a lane cannot read (a cut that was no boundary, a text no reader takes) sends the whole
  text to one reader.
- **The inliner's first walk.** Before its first round the inliner needs of every function its size and cost, the calls
  it makes, its largest register, the functions it calls directly (for the call cycles) and what in its body refuses a
  copy: one walk of each function by a lane (`walk_range`), which writes nothing of the pass. The rounds that make the
  copies are one thread's: a copy's number, the size limits and what a later caller sees of a callee all depend on the
  copies made before it.
- **Measuring.** `--parts` needs every function's size before it lays the parts out: the lanes measure, each about the same
  number of nodes, and the layout is one thread's.
- **The parts' text.** A lane for each part collects the names it uses and writes its forms to a String; the lists that
  need every part's names, and the files, are one thread's. (Without threads, forked processes write the parts.)

Under CRuby, and in a helper built without threads, the same code reads and measures in one go. `sqlite3.c`'s 19.7 MB of IR,
32 processors, seconds:

| | Read | All passes, `--parts=8` | `nfcc -c sqlite3.c` | Peak memory of the passes |
| --- | ---: | ---: | ---: | ---: |
| 4-byte values, no lanes (before) | 0.29 | 1.34 | 2.87 | 162 MB |
| 8-byte values, threads, `--jobs=1` | | 1.20 | | 222 MB |
| 8 lanes | 0.09 | 0.92 | 2.36 | 317 MB |

With the unused definitions left out and the parts' text made by lanes too (and a lane's literals kept, `mrbbc-thread-ractor.md`),
milliseconds on the same file and on a C++ unit of five standard headers (2.4 MB of IR), old and new timed in turn:

| | Left out | Parts | All passes | Compile |
| --- | ---: | ---: | ---: | ---: |
| `sqlite3.c`, before | 185 | 140 to 240 | 950 | 2,380 |
| `sqlite3.c`, now | 75 | 90 | 800 | 2,220 |
| C++ unit, before | 32 | | 65 | 485 |
| C++ unit, now | 12 | | 49 | 474 |

The objects are the same. The passes' peak memory on `sqlite3.c` is 402 MB where it was 357: a lane's garbage waits for
its end. `NFCXX_IR_FLAT_TIMES=1` prints each step's time. A lane is slower than the first thread at the same work (its caches start
cold, and the processor gives eight busy cores less than one), so a step under about 50 ms gains little, and the steps that
are left are the ones that are one thread's by nature.

With the inliner's first walk by lanes (and a rewritten caller put together in arrays of its own instead of a buffer that
is then copied), the inliner takes 117 ms on `sqlite3.c` where it took 165, all passes 583 where they took 638 and the
compile 1.86 s where it took 1.94; the object is the same and the passes' peak memory 442 MB where it was 421. Of those
117 ms about 20 are the walk and 50 the copies; some 35 are the collector's, which runs as the rewritten callers are
allocated. A collection walks every array of the module, so the passes as a whole spend 70 to 120 ms in it here. A later
first collection (`gc_first: 128` in `scripts/nfcxx-mrbbc.rb`) takes 24 ms off this file but adds 15 to 18 MB to a
unit of ordinary size, which no collection slows: not done. Freezing the functions' arrays (the runtime's tenured objects) was tried
too and measured no faster.

The 8-byte layout alone is a quarter faster than the 4-byte one here and a third larger; the lanes' garbage is not collected
until they end, which is the rest of the memory. The object is the same. What is left of the passes is the inliner's rounds,
which follow the module's call graph, and the hoist of pure calls (0.10 s), whose rewrite is one thread's.

## What it does not take

Exit status 3, with nothing written: dynamic exception specifications (`eh-spec`, C++14), device modules, `--inline-policy`,
`--inline-trace` and every other pass of `pathb-ir-opt.rb` (`--sroa`, `--forward` ...), SYCL sub-group sizes and work-group statics, a
by-value parameter without its size, and registers with names (`%r`; only test files have the last two).

## In the driver

`pathb-cc.rb` runs the compiled helper (`pathb-ir-flat` of `scripts/nfcxx-mrbbc.rb`) at any size, or the script under CRuby when the
helper is not built. On any status but 0 it runs `pathb-ir-opt.rb` as before. `NFCXX_PATHB_IR_FLAT_BACKEND=ruby|mrbbc` picks one, and
`NFCXX_PATHB_IR_OPT_BACKEND=ruby|mrbbc` turns the flat one off.

## Measurements

`nfcast_nodes.cpp`'s IR (34 MB, 2.6 million nodes; 15,715 calls inlined; 57 MB written), without the EH passes and
`--hoist-pure` (`--prune-unused --inline --scope-facts --max-caller=30000`). Milliseconds:

| | Read | Prune | Inline | Prune | Write | Whole run | Peak memory |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Nested, compiled by mrbbc | 1,040 | 620 | 8,740 | 1,880 | 1,200 | 12.3 s | 2,516 MB |
| Flat, compiled by mrbbc | 760 | 70 | 1,660 | 100 | 590 | 3.0 s | 633 MB |
| Flat, compiled for less memory (below) | | | | | | 3.3 s | 277 MB |
| Nested, CRuby 3.3 | 3,720 | 2,400 | 15,130 | 3,280 | 1,530 | 19.5 s | 713 MB |
| Flat, CRuby 3.3 | 2,790 | 150 | 3,730 | 270 | 930 | 7.7 s | 268 MB |

(The columns are from a build with timers, in one process, before the buffers were reused; the whole run is the program itself.)
`scripts/pathb-ir-opt-par.rb --jobs=4` takes 14.2 s for the same options.

With all of the driver's passes, as whole runs:

| | Time | Peak memory |
| --- | ---: | ---: |
| `pathb-ir-opt.rb` under CRuby 3.3 (what the driver ran for a unit of this size) | 23.0 s | 723 MB |
| `pathb-ir-opt.rb`, compiled | 14.2 s | 2,520 MB |
| `pathb-ir-flat.rb` under CRuby 3.3 | 9.0 s | 270 MB |
| `pathb-ir-flat.rb`, compiled as the driver's helper | 3.7 s | 268 MB |

## Memory

The arrays are 75 MB at their largest (4.9 million nodes, two values of 8 bytes). The rest of the peak is garbage that waits for a
collection, as the runtime collects after 3 times the live bytes were allocated, and buffers larger than what they hold. So:

- The buffers of a visit (the caller, the copy, the hoisted slots) are reused, and what is kept is copied to its size.
- The runtime makes the first buffer of an Array the size that was asked for (`ary_reserve` in `tests/mrbbc/runtime/mrbrt.c`); it was
  rounded up to a power of two, so a slice or a `dup` was a quarter unused on average.
- `MRBBC_VALUE=4 RT_CFLAGS=-DMRBBC_GC_GROWTH_PERCENT=50` when the helper is built (`gc_growth` and `small_values` in `scripts/nfcxx-mrbbc.rb`; the
  4-byte values on x86-64 Linux only, as the runtime has them on no other 64-bit host): values of 4 bytes, and a collection after half the
  live bytes. With 4-byte values and 100 percent it is 375 MB and 3.1 s; with 8-byte values and 100 percent, 434 MB and 3.2 s. These
  are settings of one build: with a collection after half the live bytes (or 64 MB, if more), the nested form took 17.7 s, not 12.7 s.

The compiled `pathb-ir-opt.rb` takes about 75 bytes for a byte of IR here, and so has a limit of 2.5 MB of IR in the driver
(`NFCXX_IR_OPT_MRBBC_MAX`). The flat one takes about 8 and has none.

## Tests

`tests/pathb-ir-flat/run.sh` compares the two scripts on every IR file of the test suites, on files with one function for each rule
of the inliner, and, given files as arguments, on those.
