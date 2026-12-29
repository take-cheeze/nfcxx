# Sharing inline and template functions across files

[Clangwerk](https://github.com/bonninr/clangwerk) reports 218,913 inline and template functions emitted over the files of
RocksDB, 66,025 of them distinct, and generates each once. This measures the same for nfcxx and asks whether a cross-file
"claim once" table is worth building (measured 2026-12-28, x86-64 Linux, 4 cores).

**Verdict: not now.** Duplication is high (about 60% of the emitted functions over 105 RocksDB files), but the duplicates cost
much less of the compile than their share: with a table that removes them as if for free, 6.5% to 18.5% of front end plus back
end on Path B and 9% to 31% on the gcc backend, on the sets below. Those are upper bounds (the removed functions are not inlined
either). The two variants that keep inlining made the compile slower. The front end, 11% to 60% of those sums, is not saved at all.

## Tool

    ruby scripts/shared-instantiation.rb count OBJ...
    ruby scripts/shared-instantiation.rb measure --backend=gcc|pathb --out=DIR [--claimed=drop] [--flags=...] SRC...

`count` reports weak `FUNC` symbols defined by the objects (`readelf -sW`; aliases such as C1/C2 are one body), distinct names,
bytes and duplicate bytes, split into template (the demangled name has a `<`) and other inline. `measure` compiles each file by
the driver's stages (front end; back end), then runs the back end again without what an earlier file of the list emitted, and
reports CPU seconds. It claims in list order.

| `--claimed` | gcc backend | Path B |
| --- | --- | --- |
| `inline` (default) | `extern inline` with `gnu_inline`: the body may be inlined, no out-of-line copy | inlined as usual, then dropped, as thin LTO's copies (`PATHB_DROP_LIST`, `--drop-imported`) |
| `drop` | the definition becomes a declaration | the function is removed from the IR |

## Counts

RocksDB `7391ca87`, the 105 of 106 non-test `db/`, `table/`, `util/` `.cc` files that compile without gtest, `-std=c++20`:

| compiler | emitted | distinct | duplicate | duplicate bytes / all function bytes |
| --- | --- | --- | --- | --- |
| nfcxx gcc backend | 92,141 | 37,647 | 59.1% | 39.2% |
| nfcxx Path B (default) | 26,804 | 12,411 | 53.7% | 29.0% |
| g++ 13 `-O0` | 78,780 | 33,432 | 57.6% | 38.8% |
| g++ 13 `-O2` | 4,531 | 2,385 | 47.4% | 11.2% |

Path B emits fewer because it prunes what nothing references after inlining (`--prune-unused`). The share grows with the number
of files (gcc backend, evenly spaced subsets): 29.9% at 10, 45.8% at 21, 42.7% at 40, 55.1% at 70, 59.1% at 105. Two different
21-file samples gave 25% and 48%, so small samples vary a lot.

Smaller sets (templates are 90% or more of the emitted bodies in the first two):

| set | backend | emitted | distinct | duplicate |
| --- | --- | --- | --- | --- |
| `tests/multi-tu/{main,a,b,c}.cpp` | Path B | 280 | 163 | 41.8% |
| | gcc | 791 | 468 | 40.8% |
| `tools/pathb-cg/*.cpp` (22 files) | Path B | 5,199 | 2,217 | 57.4% |
| | gcc | 17,789 | 6,816 | 61.7% |

## Time

CPU seconds, summed over the files. "Saved" is what the second back-end run saved, as a share of front end plus back end.
Other agents shared the machine (load 0.2 to 6); single runs, so differences of a few percent are noise.

| set | backend | front | back | `drop`: back / saved | `inline`: back / saved |
| --- | --- | --- | --- | --- | --- |
| multi-tu (4) | Path B | 2.1 | 6.0 | 4.8 / 14% | 7.3 / -18% |
| multi-tu (4) | gcc | 1.8 | 2.5 | 1.7 / 19% | 2.8 / -4% |
| pathb-cg (22) | Path B | 17.3 | 145.3 | 115.2 / 18.5% | 166.9 / -12.5% |
| pathb-cg (22) | gcc | 15.6 | 75.7 | 47.0 / 31% | 122.9 / -49% |
| RocksDB A (21) | Path B | 71.7 | 154.8 | 140.0 / 6.5% | 176.0 / -9% |
| RocksDB A (21) | gcc | 66.8 | 60.4 | 48.8 / 9% | 65.5 / -3.5% |
| RocksDB B (21) | Path B | 75.5 | 138.0 | 119.2 / 9% | not run |
| RocksDB B (21) | gcc | 71.0 | 47.7 | 29.1 / 16% | not run |

A is every fifth of the 106 files in name order; B is 21 files evenly spaced, offset from A. The pathb-cg and multi-tu programs
linked from the `drop` objects give the same output as from the ordinary ones (Path B; multi-tu also with gcc).

Why `inline` loses:

- gcc: an `extern inline` function is inlined far more readily than the ordinary external function it replaces (`gcc-cc` hides
  `weak` from gcc so that it can inline at all). In multi-tu `a.cpp` the assembly grew from 14,392 to 16,784 lines.
- Path B: the dropped functions still go through the front end, the IR text and the passes; the reason some files then take
  longer than without the drop list was not looked into.

Where the time goes by file is uneven: in pathb-cg with Path B `drop`, the front end is a tenth and the back end dominates,
while on RocksDB with gcc the front end is the larger part.

## `--instantiate`

It only reaches the gcc backend (Path B ignores it). The driver's default is `used`; `auto` leaves instantiation to EDG's
prelinker, which is itself a claim table for templates: it assigns each to one object, recompiles that object at link time,
and keeps the assignment in `.ti` files.

| set | mode | `-c` + link CPU s | recompiles at link | emitted / distinct after link | binary bytes |
| --- | --- | --- | --- | --- | --- |
| multi-tu | `used` | 6.2 + 0.7 | 0 | 791 / 468 | 249,232 |
| | `auto` | 5.8 + 4.9 | 4 | 798 / 468 | 361,216 |
| pathb-cg | `used` | 100.4 + 0.8 | 0 | 17,789 / 6,816 | 3,237,832 |
| | `auto` | 75.5 + 74.3 | 19 | 14,892 / 6,803 | 4,916,192 |

`auto` shortens the first compile by a quarter and makes the whole build 48% to 60% slower: the recompiles redo a whole unit,
front end included, one after another. Duplicates remain (54% on pathb-cg) because inline functions, in-class members of class
templates among them, are still emitted by every user. Binaries are bigger: `auto` does not pass `--gc-sections`.

## Where a table would hook in

- **Path B**, after the IR passes, so that inlining is unchanged: `scripts/pathb-cc.rb` already has this for thin LTO
  (`thin_drop`, `--drop-imported`), and `PATHB_DROP_LIST` feeds it a list. Making it pay needs the cost above found first.
  Saving front-end time would need EDG to skip the body in `be/nfcxx_ir.c`, which loses the inlining.
- **gcc backend**, a filter on EDG's C in `scripts/gcc-cc.rb`. It can only choose between losing inlining and inlining more.

What a real table would also have to handle, none of it measured here:

- An object stops being self-contained: if the claiming file changes, stops using the function or leaves the build, the others
  must be recompiled. A static library member holding the only copy must be pulled in.
- Which file claims depends on the order of a parallel build, against `docs/notes/reproducible.md`, and the cache key of a
  compile would have to cover the claims.
- The same name can have different bodies (per-file flags).

The alternatives keep objects self-contained or already exist: `-flto` merges the modules before code generation
(`docs/notes/pathb-lto.md`), and a content-addressed per-function cache would reuse code for equal IR without claims
(`scripts/pathb-function-cache.rb` does this for the mrustc route only; how often IR is equal across C++ files after inlining
is unmeasured).
