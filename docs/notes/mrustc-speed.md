# Rust compile and runtime measurements

See the [Rust and Relax roadmap](rust-relax-roadmap.md) for the remaining gaps and proposed targets.

The workload in `tests/mrustc/speed.rs` runs unchanged through nfcxx, rustc and
[Makepad Relax](https://github.com/makepad/relax/tree/044548143c2c52f8a9b96765ab65a630052bb6fc).
It checks a dependent integer recurrence, a repeated slice reduction, and a dependent
floating-point recurrence. Each produces a checksum, including the exact bits of the final
floating-point value. The runner rejects a mismatch on any pass.

## Reproduce

Build mrustc with the project setup script (`tools/pathb-cg` builds itself). Build Relax at the linked revision
with `cargo build --release -p relax-runner --bin relax` in its checkout. Keep that checkout
in place so Relax can find its library sources. Run from nfcxx with Python 3.

```sh
python3 tests/mrustc/compare-speed.py --relax /path/to/relax/target/release/relax \
  --trials 5 --optimized
```

To include an older driver, add `--baseline /path/to/older/scripts/mrustc-monomir.sh`.
Set `MRUSTC`, `MRUSTC_STD` and `NFCXX_QBE` to absolute paths to share the same tools across
both checkouts. Leave `NFCXX_QBE` unset to compare each checkout's own code generator.
`--optimized` passes `-O` to both mrustc drivers. Omit it to measure their default flags.
On Linux x86-64 the driver prefers LLD when installed. Add `--linker bfd` to
measure a separate row with GNU ld.bfd on systems that provide it.

## Method

Each trial rotates tool order and creates a fresh package and cache per tool. All times
are wall-clock milliseconds. Compiler builds, standard library builds and checkout time
are excluded. The OS file cache is left alone.

- **Compile** covers the initial native compile and link. Relax compiles lazily, so it has
  no separate native build time in this test.
- **Ready** measures invocation through the first flushed line of the program, including
  any compile and link. **Repeat** measures another invocation in the same directory.
  **Edit** changes the integer seed and invokes the tool again. Every invocation starts a
  new process. This does not measure live patching into an existing Relax process.
- **Kernels** use Rust's monotonic clock inside the program. Each sample takes the median
  of the last three of seven passes on the repeat invocation. Allocation, startup and
  printing are outside the timed loops. The reported result is the median across trials.
- Rustc uses `--edition 2021 -O` directly and recompiles every time. The nfcxx driver uses
  its local object cache and always relinks. Relax uses `run --quiet` with its normal cache.
  These are development workflows with different checking and optimization behavior.
  The nfcxx driver does not invoke the separate borrow checker.

## What changed

A bytewise zero-fill takes the address of a scalar local and prevents Path B from promoting
it to an SSA value. Typed zero stores preserve initialization and allow promotion. For integer
ranges and slices of primitive numbers, the translator recognizes an iterator step followed
by a switch on its Option. It compares the cursor with the end, advances on success, and
stores the payload at the offset in the MIR layout. Other iterator types and uses that need
the whole Option keep the original call. Borrow checking uses the original MIR.

The cache can use OpenSSL's SHA-256 implementation when available. The Rust driver also
accepts `NFCXX_LD=lld` to change the linker without invalidating the object cache.

## Results

Five trials on Linux x86-64, AMD Ryzen AI Max+ 395, with rustc 1.99.0, Relax
`044548143` built in release mode, and LLD 21.1.8. The baseline is nfcxx `136f508bc`.
Both nfcxx drivers used the same mrustc 1.90-targeting compiler, crate files and QBE.
The machine was shared and CPU load varied substantially. These numbers are specific
to this workload. All checksums matched rustc, including after the seed edit.

| Median ms | Compile | Ready | Repeat | Edit | Integer | Slice | Float |
|---|---:|---:|---:|---:|---:|---:|---:|
| nfcxx before | 3107 | 3108 | 538 | 3213 | 14.98 | 30.42 | 15.29 |
| nfcxx | 3520 | 3522 | 561 | 3785 | 9.93 | 4.09 | 7.96 |
| nfcxx with LLD | 2533 | 2536 | 246 | 3134 | 9.35 | 3.37 | 7.41 |
| Relax | — | 787 | 61 | 165 | 9.63 | 1.98 | 5.56 |
| rustc -O | 120 | 121 | 120 | 128 | 8.72 | 0.65 | 5.22 |

With the same linker, the slice reduction took about one seventh of its former time and
the floating-point recurrence about half. Default build medians increased. Cold nfcxx builds
ranged from 2.9 to 3.9 seconds, compared with 2.1 to 4.2 seconds before. The run does not
establish a default compile-time improvement. Changing only the linker should have little
effect on kernel times, so treat the spread between the two current nfcxx rows as noise.

The clearest build improvement was on repeated links with LLD. Relax still reached the
first line much sooner after edits. The native driver reloads and binds the standard library
on each cache miss. Those phases and reuse across source edits are the next compile-time
targets. The remaining slice gap makes vectorization worth testing separately.

## Function reuse after edits

A separate five-trial run used the default linker and commit `b6350ba50` as the
`--baseline` above. Use these rows together since host load differed from the
earlier run. Times are median milliseconds to first output.

| Driver | Ready | Repeat | Edit |
| --- | ---: | ---: | ---: |
| Object cache only | 2051 | 256 | 2066 |
| Object and function caches | 2089 | 313 | 1936 |
| Relax | 300 | 26 | 65 |

After the seed edit, 107 of 115 reachable functions reused optimized SSA. In four
of five trials the edit finished sooner. The median fell by 6%. Cold and repeat
medians increased in this sample. An unchanged object hit skips the function cache.

To isolate backend work, retain both IR files with `MRUSTC_NFCC_KEEP=1`. For each
pair, populate a fresh `NFCXX_CACHE` with the original IR and time the edited IR
with and without the Ruby preload, alternating order. For example, with absolute
paths to both retained files and `NFCXX_QBE` set to the built QBE executable, run

```sh
export NFCXX_CACHE=$(mktemp -d)
ruby -r./scripts/pathb-function-cache.rb scripts/pathb-ssa-build -o original.s "$original"
time ruby scripts/pathb-ssa-build -o clean.s "$edited"
time ruby -r./scripts/pathb-function-cache.rb scripts/pathb-ssa-build -o incremental.s "$edited"
cmp clean.s incremental.s
```

Across five pairs, median IR-to-assembly time fell from 514 to 447 ms (13%).
All five assembly comparisons were byte-identical. This measurement excludes
mrustc, MIR translation, the assembler and linking.

## Persistent frontend

After building the session helper, run the recovery test and benchmark with

```sh
NFCXX_LD=lld python3 tests/mrustc/run-session.py --trials 5
```

The script checks an unchanged build, recovery after a syntax error and an edit
to an included file. It then warms independent caches with the same benchmark
and alternates driver order over five seed edits. It times compilation through
linking and checks all seven rounds of kernel results outside the timed region.

On the shared Linux host the ordinary driver took a median 3279 ms and the
session took 2529 ms (23% less). All five edits were faster in the session.
Both drivers used LLD and function reuse. This comparison excludes the one-time
session startup and preload. Host load varied between runs, so compare within
this pair.

### Binary crates with dependencies

The session can also run the binary crate flags used by the
[real-world fixtures](mrustc-monomir.md). On shared Linux x86-64 with
LLD and separate SSA caches, the median compile and link times over
three edits per application were as follows.

| Application | Ordinary driver | Session | Reduction |
| --- | ---: | ---: | ---: |
| 12-crate batch | 3556 ms | 3198 ms | 10.1% |
| clap | 2731 ms | 2313 ms | 15.3% |
| regex | 2667 ms | 2374 ms | 11.0% |
| serde-json | 3183 ms | 2934 ms | 7.8% |

Both drivers compiled the original source once before timing. Driver order
alternated on each edit. The edits changed the itoa input, count multiplier,
release year and JSON integer offset respectively. All 32 runs matched the
expected output for their revision. These timings exclude dependency builds,
session startup and application execution. The session preloads core, alloc
and std. Third-party crates still load in each child.

## Optimized slice and linker comparison

Five rotated trials with `--optimized` on Linux x86-64 (Ryzen AI Max+ 395,
rustc 1.99.0, Relax 044548143). Each mrustc driver used its own QBE and
default linker. The new driver picked LLD 21.1.8. Times are medians in ms.

| Tool | First output | Repeat | Edit | Integer | Slice | Float |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| nfcxx 35e6d32e1 | 1827.49 | 210.42 | 1596.73 | 6.794 | 1.155 | 5.463 |
| nfcxx with masked sums | 1622.85 | 78.64 | 1418.79 | 7.124 | 0.365 | 4.310 |
| rustc | 86.22 | 85.25 | 87.60 | 6.987 | 0.512 | 4.208 |
| Relax | 267.46 | 21.72 | 57.45 | 7.274 | 1.246 | 4.308 |

All checksums agreed. The integer median rose about 5% with overlapping
trial times. Fresh and edited builds remain much slower than either peer.
The repeat measurement includes relinking and benefits from the linker change.

## Fresh frontend measurements

Save a copy of the previous mrustc binary before rebuilding. When both versions
accept the same library format, use the same `MRUSTC_STD` for both.

```sh
python3 tests/mrustc/compare-frontend.py --baseline /path/to/previous/mrustc
```

Each invocation starts a new compiler process with `-O`. The runner discards
one warmup pair, alternates order, and compares the complete MIR after each
pair. The measurement ends before Ruby translation, SSA construction and linking.
On the Ryzen AI Max+ 395, the single-byte metadata reader reduced the median
for `speed.rs` from 755.9 to 694.0 ms over seven pairs against the previous
tree `7d1d6f60`. The compiler binaries shared the same Rust 1.90 library files.

## Parallel SSA and cached token arrays

Five rotated trials on Linux x86-64 with `--optimized`, Relax 044548143,
rustc 1.99.0 and the same mrustc, standard library and QBE for both drivers.
The standalone drivers used separate object caches and LLD. Times are
medians in milliseconds on a shared host.

| Tool | First output | Repeat | Edit | Integer | Slice | Float |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| nfcxx 0fa2018cc | 1353.22 | 79.98 | 1144.68 | 6.107 | 0.315 | 3.661 |
| nfcxx with parallel SSA from 256 KiB | 1216.29 | 72.39 | 1079.43 | 6.163 | 0.310 | 3.700 |
| rustc | 87.02 | 87.18 | 87.92 | 6.104 | 0.441 | 3.608 |
| Relax | 249.02 | 22.31 | 56.43 | 6.137 | 1.011 | 3.635 |

Checksums matched on every pass. Relax can defer compilation until after the
first output. The standalone nfcxx edit includes a fresh mrustc frontend
and link. Even a full object hit still validates inputs and links.

In a separate `run-object-cache.py --trials 3` comparison, a one-function
edit in a persistent session with the experimental object cache went from
547 to 487 ms. Seven of eight large integer functions reused machine code.
That workload and compiler lifetime differ from the standalone comparison.

## Editing with a persistent frontend

On Linux, rebuild the helper with `scripts/setup-mrustc-session.sh` and add
`--session` to the `compare-speed.py --optimized` command. Each trial starts
a fresh compiler parent inside the first timed build and keeps it for the
repeat and source edit. The standalone and session rows use separate caches.
The runner checks all seven output rows against the other tools after every build.

Five rotated trials on the same shared Linux host gave these medians in ms.

| Tool | First output | Repeat | Edit |
| --- | ---: | ---: | ---: |
| nfcxx standalone | 1472.79 | 72.06 | 1295.53 |
| nfcxx session | 1375.80 | 68.85 | 559.12 |
| Relax 044548143 | 279.21 | 35.67 | 79.43 |
| rustc 1.99.0 | 97.36 | 97.14 | 91.35 |

The session still checks and generates MIR for the program on source edits,
translates to Path B, emits QBE output and links the executable. Relax can
defer work until after first output.

A separate seven-pair comparison isolated the session teardown change.
With the same driver and independent caches, median optimized edit builds
went from 676 ms with the session helper from `3950d92e7` to 522 ms when
the kernel reclaimed the child's bound crate graph. Repeatedly compiling
the unchanged source directly through the two helpers produced byte-identical
MIR. Child minor page faults dropped from 62,803 to 2,312 per request over
12 warm requests. Parent resident memory stayed constant in each run.

## Reusing translated functions

Seven alternating pairs of edits to the seed in `speed.rs` were built with
`-O`, independent caches and the same persistent mrustc frontend. Median
build time after warmup was 545 ms with the driver from `4b50d2c90` and
512 ms with the translation cache. The edited module reused 49 of 58
translations and 54 of 55 optimized SSA functions. All checksums agreed.

In a separate three-trial run with `--session --optimized`, median time
from source edit to first output was 585 ms for the session, 1296 ms for
the standalone driver, 94 ms for rustc and 62 ms for Relax. Timings vary
on this shared host. Use the paired results to estimate the change itself.

## Reusing QBE function text

Eleven alternating pairs of optimized seed edits in persistent sessions with
independent caches took a median 493 ms with the driver from `a2874c526` and
462 ms with cached emission. After the first edit, ten edits reused QBE text
for 54 of 55 functions. The checksums agreed on every run.

The separate ten-function object-cache workload in `run-object-cache.py`
took a median 442 ms per edit with the previous object cache and 426 ms
with early reuse of floating-point objects and the emission cache. This
five-edit run also measured 452 ms with per-function machine-code reuse disabled.
The workload checks outputs against rustc, including the floating-point bits.

### Reusing the Ruby object cache helper

Compared with `28bafe003`, keeping the helper alive reduced median warm
build time from 54 to 44 ms over 15 paired rebuilds of an unchanged program
that prints one line. Across 11 paired seed edits to `tests/mrustc/speed.rs`,
the median fell from 499 to 474 ms. Both sessions used `-O`, separate cache
directories and the same compiler and QBE. Each pair alternated build order
and checked program output after timing. These local measurements include
linking and exclude the first build. The edit timings overlap across runs.

## Starting the frontend from a saved library image

The [snapshot compiler](mrustc-monomir.md#starting-from-a-saved-library-image-on-linux-x86-64)
is the driver's default on Linux x86-64. Measure the frontend alone with the
previous compiler as the baseline. Compile once first so the image exists.

```sh
MRUSTC=build/mrustc/src/bin/mrustc-snapshot \
  python3 tests/mrustc/compare-frontend.py --baseline /path/to/previous/mrustc --trials 9 [source.rs]
```

Nine alternating pairs with `-O` on a 4-core Xeon at 2.1 GHz (a cloud
container), each a new process, each pair's MIR compared byte for byte.
The baseline is the compiler of tree `c0ea3310`. Medians in milliseconds.

| Source | Previous mrustc | Snapshot compiler |
| --- | ---: | ---: |
| `hello.rs` | 1093.1 | 9.9 |
| `speed.rs` | 1176.7 | 72.3 |
| `hashing.rs` | 1257.7 | 160.5 |

The ordinary compiler with the two frontend patches and no image took 1135.4 ms
for `speed.rs` against 1178.2 ms in a separate seven-pair run. For scale, a
whole `rustc -O` compile and link of `speed.rs` takes about 180 ms on this host.

What is left in the frontend is the program's own work: `hashing.rs` spends
its time monomorphising and inlining the standard library's hash map.

The shared benchmark with Relax `044548143`, rustc 1.97.0 and LLD 18.1.3 on
the same host, five rotated trials with `--optimized --session`. `nfcxx before`
is the driver of `5ec965a9` using the same compiler without an image.
Medians in milliseconds.

| Tool | First output | Repeat | Edit |
| --- | ---: | ---: | ---: |
| nfcxx before | 2075.81 | 70.35 | 1780.17 |
| nfcxx | 1011.58 | 73.30 | 722.79 |
| nfcxx session | 1998.11 | 45.78 | 591.63 |
| rustc | 180.75 | 177.23 | 190.16 |
| Relax | 510.78 | 43.90 | 117.30 |

Checksums matched on every pass. The first nfcxx build in each trial wrote
the image, so its first output includes loading the libraries. The session
row starts its own compiler parent, which does not read the image. After an
edit the frontend is now about a tenth of the standalone build. The rest
is MIR translation and SSA construction in Ruby, QBE, the assembler and the
link. This host has no compiled `pathb-ssa-build`, so those stages ran in Ruby.

### With the compiled helpers and a session on the image

A later run on the same host with the compiled helpers built
(`scripts/setup-mrbbc-scripts.sh`), five rotated trials, `--optimized --session`.
`nfcxx before` is the driver of `4bf287fe`. Medians in milliseconds.

| Tool | First output | Repeat | Edit |
| --- | ---: | ---: | ---: |
| nfcxx before | 1182.45 | 68.66 | 755.52 |
| nfcxx | 1046.40 | 70.53 | 724.95 |
| nfcxx session | 969.34 | 45.22 | 590.61 |
| rustc | 194.94 | 184.56 | 189.29 |
| Relax | 526.14 | 45.26 | 123.85 |

The session now runs the snapshot compiler, so its first output no longer
includes a compiler parent loading the libraries (1998 ms in the run above).
After a cold build with the compiled SSA helper the driver fills the function
cache in the background, which the edit then uses.

A process timeline of one standalone edit (`strace -f -tt -e trace=execve`,
which adds some overhead) shows where the rest goes: cache lookup 46 ms,
mrustc 74 ms, MIR probe 18 ms, `monomir-to-pathb.rb` 153 ms,
`pathb-ssa-build` 418 ms including 48 ms of QBE, assembler 8 ms, link 86 ms,
cache writes 33 ms. Shell glue between them is about 20 ms.
Sampling both Ruby stages shows no single hot spot: string scanning, garbage
collection and cache key hashing lead, each under a fifth of its stage.
On this host the compiled SSA helper took 529 to 570 ms for the whole module
against 490 to 552 ms for the Ruby helper on four processes, and YJIT (Ruby 4.0.6)
made the translator slower. Mold linked in 48 to 54 ms against 56 to 65 ms for LLD.

## Where an edit build's time goes (standalone driver, 2026-12-23)

`tests/mrustc/speed.rs -O`, one edited literal, warm caches, about 720 ms (rustc: about 170 ms). From an `execve` timeline and
a wall-clock stackprof of each Ruby stage:

| stage | ms |
| --- | --- |
| pathb-ssa-build (Ruby, function cache: 54 of 55 hits) | 270-285 |
| monomir-to-pathb.rb | about 150 |
| link (cc, LLD) | about 80 |
| mrustc from the saved image | 75 |
| cache lookup, probe and the two stores | 22 + 17 + 33 (after the link) |
| qbe (inside the SSA stage) | 36 |

The IR text is not the cost on this path. The function cache replaces each cached function by its header before the
module is read, so `read_forms` is 15 ms and the JSON decode of the cached forms 14 ms; reading the whole 565 KB IR, as a
build without the cache does, is 75 ms (47 ms of it the tokenizer), against 9 ms for `Marshal.load` of the same forms.
The translator writes the IR as text and never holds it as forms, so a binary hand-over would have to build them there first.
The SSA stage's time is spread over the wait for QBE (about 45 ms), the module context (32 ms), the emission keys (a
`Marshal.dump` and a SHA-256 per function, about 30 ms), 110 small cache files (16 ms) and the collector (9%); the
translator's over `String#scan` and `Regexp#match` on the MIR text (about 30%) and the collector (18%). Each Ruby stage
also starts and loads its scripts in about 35 ms, which the session's backend worker (`scripts/mrustc-backend-session.rb`)
already avoids.

The cache helper hashed the compiler and the library's metadata at every lookup and store (IO and SHA-256 were 80% of its
profile); it now keeps each file's digest with the file's identity (`FileDigests` in `scripts/mrustc-cache.rb`), which
took the lookup from 41 ms to 22 ms.

## The assembly cache

With a cache directory, a function's assembly is kept by a key of its MIR, and a later build that finds the entry does not
lower the function at all: the translator leaves it out of the IR, the SSA step never sees it, and its text is appended to
the module's assembly. `MonomirAsmCache` (`scripts/monomir-function-cache.rb`) is the translator's side and
`PathbAsmCache` (`scripts/pathb-function-cache.rb`) the SSA step's; the entries are in `<cache>/mrustc/asm/<version>/`.
`NFCXX_NO_ASM_CACHE=1` turns it off, and so do the object cache (`NFCXX_SSA_OBJECT_CACHE=1`), `MRUSTC_MONOMIR_OWN`, a
source that is not self-contained (no `mir-context`) and the compiled SSA helper, which has no hooks.

What an entry's key covers:

- The version: `mir-context` (the toolchain, the scripts, the options and the library metadata). A change to it
  restores nothing.
- What the function can reach of the module's types, statics' types, function headers, linked names, drop plans and
  forwarders (`MonomirScope`): the records of the names in its text, of the names in those records, and so on. All of
  these tables were in the version at first, so an edit that added a function, a type or another instance of a library's
  generic lowered every function again. The lowering looks things up by mangled name (or by a path in its own text)
  and walks over no table, which `tests/mrustc/check-scope.rb` checks by tracing every lookup for every function of the test
  programs. A name in no mangled form (`main#`) is in the version. The digests are kept in `<cache>/mrustc/scope/`, by a
  digest of the tables, since most edits change none of them (4 ms for the keys of `speed.rs` in place of 10 to 15).
- Not a static's initializer (it was in the version at first, so an edit of any string literal in the program lowered
  everything again). A text names a static and holds none of its contents; what a rewrite reads of one (the methods of a
  closure's vtable, `scripts/monomir-loops.rb`) is in the function's MIR by the time the key is made.
- The function's MIR after the whole-module rewrites, which is where the translator's inlining and specialization show.
- Not a callee's body. A function's text depends on a callee in two ways only: the translator's inlining and
  specialization, which are in the function's own MIR by then, and the exception tables' analysis (which callees let no
  exception out, the IL's `ehnothrow`), which the emitter does for a function that has tables. A function with tables is
  not stored, and the Rust route writes none. So an edited callee leaves its callers' entries in use, and a recursive
  function has one. (The first version listed the key of every function an entry reached, and lowered `main` again at
  every edit, since it reaches all of them.)

What an entry holds besides the function's text: the string and byte literals and the address cells it refers to (named
by their content or their target, so a second copy is dropped by its label) and its floating point constants. The code generator
numbers its labels through the module, so those the text defines (`.LbbN`; `tools/pathb-cg`'s `.LxbbN`, jump tables `.LxjtN_M`,
shared returns `.LxretN`) and the constants' (`.LfpN`, `.LxfpN`) are renamed by the key. `tools/pathb-cg` writes the constants as one
pool; the cache cuts it, with each constant's alignment, so an entry has only its own (`tests/mrustc/check-asm-cut.rb`). Every other symbol the text names is one
that each module of the version defines (a static, the allocator shims, another function) or a library's. A function is
not stored when its text names any other local symbol, a helper of the module's tail other than `pathb_check`, a 128-bit
helper or a TypeId object (which the translator writes only when it lowers a user of one) or a function with no key, or
when it has exception tables. `mrustc-asm-skip NAME: reason` lines in the cache log name them.

Three things keep a build with restored functions whole. The statics and functions that only restored text refers to
are roots of the SSA step's prune. The translator restores only under a version the SSA step has stored under before
(the `ok` file), since the options the SSA side refuses the cache for are part of the version. And the driver checks
that the SSA step appended what the translator left out (`asm-done`); if a backend step fails in a build that restored
anything, the backend runs once more without the cache.

A restored function's callers are compiled as if it were a library's (it is not in the IR), so its text can differ from
a full build's by the calls being assumed able to unwind; the program is the same.

Measured on `tests/mrustc/speed.rs -O`, one edited literal, nine alternating builds each: 589 ms median with the cache
and 839 ms without (the host was loaded; 566 to 698 against 647 to 950). 39 of the 55 emitted functions are restored;
the rest are the edited function's chain and the translator's fixed shims. `tests/mrustc/run-session.py` gave medians of
425 ms in the session and 561 ms outside it (524 and 654 before). What remains is the work on the whole module that no
function cache removes: the translator still reads the dump and runs its module passes (about 100 ms), and the SSA step
starts, reads the data and builds the module context (about 150 ms).

Edits of `speed.rs` in the standalone driver before and after the keys were scoped to what a function reaches, medians of
six, twice each, alternating:

| the edit | before, ms | after, ms | functions restored |
| --- | --- | --- | --- |
| the text of a `println!` in `main` | 158, 147 | 161, 148 | 54 of 66 (before too) |
| a new function, called in `main` | 442, 412 | 231, 217 | 53 of 67 (before 0) |
| a new struct and a function that returns it | 507, 545 | 246, 229 | 53 of 67 (before 0) |
| a `Vec` of another element type | 598, 533 | 268, 287 | 54 of 71 (before 0) |

Eleven of the functions that are not restored are ones that nothing refers to, which the SSA step drops and so never stores.

Tests: `tests/mrustc/run-cache.sh` (an edit of one function, of a callee, of a static, of a type or a signature, a new
function, type or library instance, a damaged entry, the switch), `tests/mrustc/check-scope.rb` and
`tests/mrustc/run-asm-cache.sh`, which builds every fixture with no cache, with every entry restored and with half of
them removed, and compares the programs' output (40 programs, 2,434 restored functions, the fixed shims among them).

### After a first build, and the cache helper

`tests/mrustc/compare-speed.py` edits the source right after the first build, and showed two things an edit a minute
later does not:

- A first build uses the compiled SSA helper, which has no hooks, and left the entries to the background run of the
  Ruby helper (`warm_ssa_cache`), which takes over a second at low priority: the first edit restored nothing.
  `scripts/pathb-asm-store.rb` now writes the entries from the compiled helper's own assembly while the build links,
  and takes the functions it stored out of the background run's copy of the IR, so that run converts only the
  functions a next build will lower (16 of 55 here) and is done sooner.
- A build that misses asked the cache helper four times (lookup, probe, store, link-store), each a Ruby start of 17 to
  35 ms. The driver now starts one helper for the build (`mrustc-cache.rb --session`, as the session does) and sends
  it the requests; `NFCXX_CACHE_ONESHOT=1` keeps a process per request. Seven edits: 456 to 545 ms against 556 to 703.

`compare-speed.py --session --optimized`, medians, first edit (the host's speed moved between the runs, so the ratio to
rustc is the comparison):

| | rustc | Relax | nfcxx | nfcxx session |
| --- | --- | --- | --- | --- |
| before, ms | 169 | 112 | 675 | 389 |
| after, ms | 206 | 127 | 533 | 469 |
| after, times rustc | 1 | 0.6 | 2.6 (was 4.0) | 2.3 (was 2.3) |

A session edit, from a trace: the frontend 83 ms, the backend worker 225 ms (the translator about 80, the SSA step
about 145 with 17 of QBE), `as` 7 ms, the link 74 ms, and about 50 ms of the driver's own commands. Turning the
collector off in either Ruby step does not help (the time goes to page faults instead; measured both standalone and in
the session's forked worker).

An edit of a leaf function (`mix` in `tests/mrustc/speed.rs`) lowers that function alone, 45 of 46 stored functions being
restored: 404 to 460 ms in the standalone driver, against 467 to 544 ms while entries listed their callees. A symbol
with a `$` (a cut name's hash) is `_x24_` in some of QBE's lines and itself in others (`tools/pathb-cg` writes it as it is); the cache compares names in one
spelling, without which `main` and the functions with such names were never stored.

## A session's memo

The function caches leave the work that is done on the whole module at every build: the translator scans the dump a
dozen times before it lowers anything, and the SSA step reads the IR. In a session the backend worker
(`scripts/mrustc-backend-session.rb`) outlives the builds, so it keeps what the last build's dump and IR gave, and the
child it forks for the next build inherits that for nothing. The worker learns a build's dump and IR after it has
answered (`memo_learn`), so learning is not on a build's path. `NFCXX_SESSION_MEMO=0` turns it off. A build outside
a session has a state from the cache ("The memo outside a session" below).

- `scripts/monomir-memo.rb`, `MonomirMemo.scan`: `String#scan` over a dump that differs from the last one in one
  region. The matches that end before the first changed byte are the old ones; the scan goes on from there, and once
  it stands past the last changed byte at a position no old match runs across, the rest are the old ones. A match
  depends on the text it covers and one character either side (no pattern of the translator looks further), so the
  result is `String#scan`'s; a pattern that matches the empty string is scanned plainly. The translator's ten scans of
  the whole dump go through it (`memo_scan`, the `MONOMIR_RE_*` patterns).
- `MonomirMemo.fetch`: a value computed from one piece of the dump, by the piece's text. A type record's parse (by its
  name and body) and the whole table of them (by the list of records), a function body's function-valued variables and
  indexed static copies, the `(abi-type ...)` lines of all the types with what computing them leaves in `$abi_table`
  and `$array_types`, and the fat reference types of the `let` statements and parameter lists (the last two by the list
  of type records, when every type is the dump's own).
- `scripts/pathb-read-memo.rb`: the IR's top-level forms that are where they were in the last text are the last
  build's forms, and only the text between them is read. The worker learns with the reader itself, one form at a time,
  so the atoms are the reader's own.

The values are shared with the worker's state: a child may change what it takes (its memory is its own), the worker
never does. `MONOMIR_MEMO_CHECK=1` and `PATHB_READ_MEMO_CHECK=1` compute each result plainly as well and stop the build
if the two differ; `tests/mrustc/run-monomir.sh --session`, which builds the 42 fixtures as successive edits of one
file, passes with both set, and `tests/mrustc/check-memo.rb` checks the scan against `String#scan` over random edits.

The worker writes its time for a build to the cache log (`mrustc-backend Nms`). An edit of a leaf function of
`tests/mrustc/speed.rs -O`: 69 to 72 ms with the memo, 91 to 96 ms without (the quiet builds of two runs each); the
translator's part went from 67 ms to about 45. What the backend still does at every build: the module passes and the
restore checks of the translator (a digest of each function's MIR), and in the SSA step the prune, the conversion of
the data, the module context and QBE on the data, besides the edited function itself.

### Statics, the fixed shims, and scans between breakers

After the memo the SSA step still took every static's data and the translator's nine fixed functions (the allocator
shims, `panic_impl`, `main`) through the reader, the prune, the conversion, the module context and QBE at each build.
Both now have assembly cache entries, in a session or not:

- A static's entry is its data block with the pieces of its initializer (the data named after it). Its text depends on
  its initializer, which is in its key, and on its type and the names it refers to, which are in the version. The translator writes the statics' lines as before and takes the restored ones out again (they are a run of
  lines; the order of the rest is as it was). A lowered function that refers to a restored static gets the
  `(global ... (extern))` declaration the translator writes for another crate's static. A thread-local static or one in
  a section of its own is not stored.
- The fixed functions have a key by their name under the version and are stored and restored like lowered ones.

`MonomirMemo.scan` takes a breaker for a pattern whose matches are far apart: a character that no match contains except
as its last, and after which the pattern matches as at the start of a text (`;` for the foreign-static pattern, a
newline for the three one-line patterns). Only the text between the breakers around the changed region is scanned;
without one the scan ran from the last match before the region, which for the foreign-static pattern was the start of
the dump.

The backend worker's CPU time for a leaf edit of `tests/mrustc/speed.rs -O` (it logs `mrustc-backend Nms cpu=Mms`),
medians on the host as it was: 108 ms with `NFCXX_SESSION_MEMO=0` and neither of these, 81 ms with the memo, 66 ms with
these too. The SSA step then sees the module's header and types, four fixed globals and the edited function:
`mrustc-ssa hits=0 misses=1`.

With those, most `(abi-type ...)` lines name a type that nothing left in the IR uses (224 lines, 13 used after a leaf
edit), and the SSA step read, converted and declared each. When the cache restored something, the translator drops the
type lines whose quoted name is in no other line: an abi-type is looked up by the name a form gives it. On the files of
one leaf edit, each step run alone nine times and the best taken: the SSA step takes 55 ms, of which 42 ms is Ruby
starting and loading its scripts (13 ms of work, with QBE); the translator 73 ms, of which 27 ms is loading. In a
session neither loads.

## The frontend, the link and the driver's commands

A session edit of a leaf function, by the driver's own trace (`set -x` with `$EPOCHREALTIME`), before: the frontend 80 to
120 ms, the backend worker about 80 ms, `as` 8 ms, the link about 52 ms, and about 25 ms in the driver's other commands
(`dirname`, `mktemp`, three command substitutions, `grep`, `grep`, `sed -i`, `sed -n`, `rm -rf`, and four requests to the
cache helper).

- The driver's commands. The script's directory is a parameter expansion; the paths of `cc`, `as` and the linker are
  found by a loop over `PATH` (`tool_path`) and not by `$(command -v ...)`, each of which is a fork; a session gives the
  build an empty directory (`NFCXX_BUILD_TMP`) and removes it itself, so there is no `mktemp` and no `rm`; the backend
  worker undoes QBE's `_x24_` escaping in the assembly and writes the crates' list, which were a `grep`, a `sed -i` and
  a `sed -n`; the assembly cache's check reads `asm-done` before it greps. What is left besides the cache requests
  (about 13 ms for four) is `as`.
- The link is of the standard library's objects at every build (12.7 MB in, 6.5 MB out). The driver takes mold where
  it is installed, else lld: 46 ms against 58 ms for this link on the host as it was (best of nine each), and the 42
  fixtures pass with it. Tried and left: `--build-id=none`, `-S`, `-s`, one thread, the objects as an archive or
  prelinked with `ld -r` (within 3 ms of lld's time); the standard library as a shared object (36 ms), which makes the
  program depend on a file in the build tree and changes which copy of a weak symbol the library's code uses.
- The frontend. With symbols (`-s` taken out of the link line in `scripts/setup-mrustc-session.sh`), `perf` shows a
  flat profile: the snapshot's allocator 16% (taking its lock only when the process has threads, and a shorter release
  path, changed nothing measurable: the time is the first touch of a freed block), type comparisons, the MIR
  validation that mrustc runs after each optimisation 4%, stream output for the dump and the name mangling 7%, page
  faults of the restored image 3%. By phase (under strace): the inlining pass over every monomorphised function is the
  largest at a quarter, then the dump, monomorphisation and type checking. Nothing here is a fix in this repository;
  the frontend's time is mrustc compiling the program whole.

After: the same trace shows three edits at 210, 230 and 284 ms (the last with a 120 ms frontend), with the frontend 73 to
78 ms, the worker 63 to 83 ms, `as` 8 to 11 ms and the link 40 to 50 ms. End to end the medians of ten edits moved
within the noise (273 to 282 ms against 272 to 284 ms), since the frontend's time varies by more than what was removed.

One frontend switch is left as it is. `MRUSTC_MIR_CHECK=none` turns off the validation mrustc runs on each function
after its optimiser (its default is `final`): the dump is the same and the frontend takes 67 to 69 ms against 73 to
77 ms (25 runs each, three times alternated). The check is mrustc's guard against its own optimiser, so with it off a
bug there is a wrong program where it was a failed build; the driver does not set it. A build with it set gets its own
snapshot image (265 MB each; the key is every `MRUSTC_` variable), and a first run under a new value rebuilds the image.

## An incremental frontend: callee-first inlining and the instance cache

Most of what the frontend does at each build it has done before: 73 of the 87 functions it monomorphises for
`tests/mrustc/speed.rs` are instances of library generics whose paths name nothing of the program. mrustc monomorphised,
optimised and inlined each of them again at every build, and those phases are about half of its time.

They could not be kept as they were, because mrustc's inlining pass (`MIR_OptimiseCrate_Inlining`) visits the functions
in the list's order, again and again until none inlines: what a function inlines depends on where its callees stand in
that order and on how far each has got, so an instance's result depends on the whole program. `scripts/mrustc-instances.patch`
changes the order for the monomir back end (the C back end, which builds the standard library, keeps the loop):

- Callee first. A function is optimised when it is first needed, after every function it calls: the inliner's lookup
  of a callee (`get_called_mir`) first brings the callee to its final form (`CalleeFirst::ensure` in `mir/optimise.cpp`).
  A function is then a function of its own MIR and its callees' final forms. A callee that is being optimised further
  up the stack (a call cycle) is not inlined, and every function that reached it is marked: its form depends on which
  member of the cycle was entered first.
- Monomorphised on demand. `Trans_Monomorphise_List` leaves the functions to the inliner
  (`Trans_Monomorphise_ListFunction`), so an instance that is not needed as MIR is not made.
- The instance cache. An instance whose path names nothing of the crate being compiled, that is not marked, and whose
  MIR does not name the crate after all (a static made by constant evaluation is the crate's, and numbered in the
  program's order) is the same in every program. After the first inlining phase the instances of the build are written
  to a file as crate metadata is (`HIR_SerialiseInstances`); the next build reads them
  (`HIR_DeserialiseInstances`, with the types bound as a loaded crate's are, `ConvertHIR_BindInstances`) and neither
  monomorphises nor optimises an instance it finds. The later phases (the second inlining phase, the cleanup of unused
  items, the dump) see its MIR as if it had been computed. The file holds the instances of the last build that added
  one.

The file's size and a hash of its bytes are kept beside it (`.sum`), and a file that does not match is not read: the
metadata reader stops the compiler on input it does not expect, which a file cut short or changed would be.

The snapshot compiler names the file (`MRUSTC_INSTANCE_CACHE`) after the image it starts from, with hashes of the
compiler with the options and of the source's path, and removes the files of an image it has to prepare again; `NFCXX_MRUSTC_INSTANCES=0`
turns the cache off, `MRUSTC_INLINE_ORDER=list` gives mrustc's loop back, and `MRUSTC_INSTANCE_STATS=1` prints what the
cache did (`mrustc-instances functions=87 pure=73 cached=73 cyclic=0 kept=73`).

The dump is the same with and without the cache: `tests/mrustc/run-instances.sh` compiles each fixture with the cache
off, and then twice in each of two passes over all of them with one cache file, so that a program finds the instances
of the program before it and then its own; the 44 fixtures' dumps are byte for byte the same (6,515 cached instances
used), and `tests/mrustc/run-snapshot.sh` compares the snapshot compiler, cache on, with the plain one. The callee-first
order itself changes the MIR (241,002 bytes to 240,986 for `speed.rs`); the 42 programs of `run-monomir.sh` pass and
the kernels of `speed.rs` take what they took (10.7, 0.83 and 9.7 ms). `bench/hash.rs` did not, which was found later:

A function that is small enough to inline can stop being so once what it calls has been inlined into it, and callee
first that always happens before a caller looks at it. `HashMap::entry` is a call and a match, but by then held the
lookup too (72 statements in 26 blocks), so it stayed a call and `bench/hash.rs` ran 364.7 million instructions where
mrustc's order gives 223.3. Such a function now has a second form for its callers (`outline` in `mir/optimise.cpp`): as
it was written, or with only light callees inlined into it (leaves of up to 24 statements), when that form is small and
the final one is not. The callers then inline what it calls themselves, as they do in mrustc's order. With it
`bench/hash.rs` runs 223.3 million again, the other four benchmarks the counts they had, and the dumps of the 49 fixtures
and benchmarks add up to 9.349 MB against 9.347 in mrustc's order. The instance cache holds one form of a function, so
one with two is made at each build: one function of 73 to 213 in three programs, and no difference in the frontend's time
that shows. `check-loops.rb` had the check for it, but nothing ran it.

The frontend's CPU time for `speed.rs -O`, 25 runs each, twice: mrustc's loop 78 to 93 ms, callee first 78 to 79 ms,
callee first with the instances cached 59 to 66 ms. A session edit of a leaf function, ten edits each, alternated: 217
and 221 ms with the cache, 261 and 242 ms without (rustc: about 200 to 214 ms in the same hour). Still done at every
build for every instance: the second inlining phase's visit, the re-enumeration that drops unused items, and the dump's
formatting.

## The first build

A first build of `tests/mrustc/speed.rs -O` with a new cache directory took about 1,100 ms: the compiled SSA helper,
which is one process, 555 ms of it, and the translator 250 ms. Both now use the machine's other cores for a build that has
nothing to restore (`NFCXX_SSA_JOBS` processes, four unless it says; `1` gives the single ones back):

- The module in parts. The translator writes the IR whole, as before, and as parts (`MONOMIR_PARTS`,
  `monomir_write_parts`): part 0 has the statics, the data and its share of the functions, the others their share alone,
  by size. A function of another part is called as a library's is, a static is declared extern where it is named, a
  literal's data goes with each part that names it, and a static function (a specialised closure, named by a hash of what
  it is) is weak there, since its caller may be in another object. Each part goes through the compiled helper and the
  assembler at the same time (`run_ssa_parts`), and `ld -r` joins the objects into the one the caches keep. The parts run
  with `--no-prune`, so the translator leaves out what nothing reaches, by the prune's own rule. This is what the assembly
  cache does to a module after an edit, done to a whole one; the cache's entries are stored from each part's assembly
  (`pathb-asm-store.rb` takes several files, each with its own labels), so the first edit restores as before.
- The functions lowered in several processes. After the module passes the translator forks: each child lowers its share
  and sends back, for each function, the lines it added and the array types it noted, and the parent puts them in the
  functions' order. A function's text does not depend on the functions before it (a literal's data is named by its bytes
  and written where it is first used, so a second copy is dropped), and the IR is the one the single process writes.

`tests/mrustc/run-parts.sh` builds every fixture both ways with the size limits off (`MONOMIR_PARTS_MIN=0`): the IR of
the processes is byte for byte the single one's and the 40 programs print the same.

Measured on the host as it was (rustc: about 215 ms): the helper on the four parts 130 to 154 ms against 437 ms for the
module whole, `ld -r` 3 ms; the translator 145 to 177 ms against 196 to 205 ms; a first build with a new cache directory
548 to 614 ms against 965 to 1,102 ms. What is left of it, by the driver's own trace: the translator about 250 ms with
the parts' writing (the largest piece now, in Ruby, with 27 ms of loading), the SSA step and assembler about 150 ms, the
first hashing of the toolchain's files for the cache 52 ms, the frontend 47 ms and the link 42 ms.

## The translator after that

A profile of the translator alone inside a session edit (a leaf function of `speed.rs`): a third of its samples were the
collector, 9% the statics' lines (written and then taken out again for the restored statics), 12% the reading and
checking of 66 cache entries, and 5% the three parses of each function header.

- The collector is off in the session's backend child for a dump under 1 MB (`NFCXX_SESSION_GC=1` keeps it on). The
  child ends with the build, and each collection marked the whole inherited heap, the memo with it. Before the memo the
  same switch gave nothing (the time went to page faults); with it, three alternated runs of nine edits gave backend
  medians of 60, 59 and 54 ms against 78, 59 and 75 ms.
- A static's IR lines and the array types that writing them notes are kept by the type records and the static's record
  (`static_ir_lines`), and a parsed function header by its text (`parse_fn_header`), each caller getting strings of
  its own.
- The worker reads and checks the assembly cache's entries of the last build when it learns (`$nfcxx_asm_entries`),
  and the next build's translator and SSA step take an entry from that and open no file for it. This one did not
  show in the medians (59 to 61 ms before and after).

The translator's own time in a session edit, eleven edits: 17 to 28 ms (it was about 67 ms before the memo). The backend
worker: medians of 58 to 60 ms against 69 and 82 ms before these three. `run-monomir.sh --session` passes with the
memo's checks on, and `run-parts.sh` still finds the IR byte for byte the single process's.

Not done, and why: a first build's translator is now 145 to 177 ms of which about 27 ms is Ruby loading the scripts,
the prologue and module passes run in one process, and the lowering is already spread over four; the profile there is
flat (regular expression scans 15% in a dozen places, the collector 20%, which turning off did not help outside the
session).

## A build's own worker

An edit outside a session started Ruby three times: the cache helper, the translator and the SSA step, the last two one
after the other, each starting the interpreter (12 ms) and loading its scripts (15 to 25 ms) before any work. A build
whose cache directory a build has filled now starts the session's backend worker for itself before the frontend
(`backend_start` in `scripts/mrustc-monomir.sh`): Ruby starts and loads both stages while mrustc runs, and both stages
then run in that one process, with the collector off as in a session. The worker keeps nothing between builds and ends
with the build; `NFCXX_BACKEND_WORKER=0` gives the two processes back. A first build still takes the compiled helper.

The worker's SSA function cache version was its own (a digest of the scripts' digests where a plain build adds them one
after another), so a session and a plain build had never shared that cache; they now do.

Measured, alternating on one cache directory, an edit of a leaf function of `speed.rs -O`: 247, 286 and 300 ms with
the worker against 346, 347, 364 and 387 ms without. `run-session.py`'s ordinary edit: a median of 322 ms where it was
446 to 483 ms (the session's own: 268 ms). `tests/mrustc/run-cache.sh` builds an edit both ways.

What Ruby still costs in such an edit: the worker's own stages 70 to 100 ms for a leaf edit (about 200 ms when the
edited function is `main`, which is real lowering), against about 60 ms in a session, where the memo saves the scans of
the dump; and the cache helper's start before the frontend, about 30 ms.

## Compiling the Ruby stages

The SSA step has had an mrbbc build since before this work; the translator has one on request
(`scripts/setup-mrbbc-scripts.rb --script=monomir-to-pathb`, `MRB_SCRIPT_LIST`). Tried for the translator, on the dump of
`speed.rs -O`, nine alternated runs each:

- As it was, the build no longer compiled (the assembly cache's hooks had no stub in `scripts/monomir-no-cache.rb`, and
  the forked lowering used `fork`, pipes and `Marshal`), and once it did it took 373 to 422 ms against CRuby's 207 to
  232 ms. A fifth of its time was the compiling of regular expressions: the runtime compiled a pattern at every
  evaluation of a literal, and of a pattern built from the same strings.
- The runtime now keeps the compiled patterns by source and options (`regex_compile` in `tests/mrbbc/runtime/mrbrt.c`,
  1,024 patterns, a Regexp past that owning its own; `tests/mrbbc/lower/regexp_pattern_cache.rb`). The translator built
  with mrbbc: 149 to 196 ms (median 172) against CRuby's 186 to 340 (median 272) in one process and 162 to 234 (median
  197) in four. The compiled SSA step, which every first build runs, gained too: 353 to 401 ms for the module whole
  where it took 437 ms, about 110 ms on the four parts where it took 130 to 154, the assembly byte for byte the same.
- In a whole build the compiled translator did not win: seven alternated builds with no cache directory gave 388 to 527
  ms with it and 381 to 432 ms with CRuby in four processes, so the driver keeps CRuby. It also has no cache hooks, so
  a build with a cache directory could not use it, and it refuses 6 of the 40 fixtures with forms the runtime lacks (a
  splat of more than 16 arguments, a Symbol block call, a MatchData index that is not an Integer; one, a range
  assignment, is rewritten in the translator). `tests/mrustc/run-parts.sh` compares its IR and parts with CRuby's where
  it runs: 34 the same.

The forked lowering is now a file of its own that the driver loads (`scripts/monomir-parallel.rb`), so the translator
compiles again, and the parts are divided by size and then by index, so any Ruby writes the same ones.

A first build with a new cache directory after this: 511 to 588 ms (rustc: about 200 ms).

### The translator's gaps, filled

The forms the translator built with mrbbc refused, or got wrong, are now the runtime's or rewritten
(`tests/mrbbc/lower/translator_gap_forms.rb`):

- A named group of a MatchData: `m[:name]`, `m["name"]`, and `begin`, `end` and `offset` of a name. A match keeps the
  pattern's names with the group each matched (`match_names`), so it does not need the Regexp afterwards.
- A splat of up to 256 arguments into `except`, `values_at`, `dig` and `slice` (it was 16).
- A Symbol block of a builtin outside the short table: `map(&:strip)` and the like go by the name, as `send(name)`
  does, with `lines`, `chomp` and `chop` of a String beside them; the refusal that is left names the method.
- `|v,|` as a block's parameters: mruby's compiler, which these builds use, reads it as `|v|`, so the element stayed
  an Array and a closure was silently not specialised (two fixtures' IR differed). The translator's two uses are
  rewritten; the compiler is as it was, so the form is still to avoid in a script built this way.

`run-parts.sh`: the IR and parts of all 40 fixtures are the same from the translator built with mrbbc, none refused.


## The translator started early

The translator was the largest part of a first build, and the plan was to take its regular expressions out by parsing
each function body once into records. A profile by source line did not support that: no site but the whole-dump scans
(6.5% together) had more than 1.3%. The phases of the process did (`speed.rs -O`, four processes, about 185 ms): Ruby's
start and the scripts' loading about 60 ms, the rest of the prologue about 25, the slowest child 55 to 65 with 11 to 13
of it the collector, and the writing of the parts, one after another, about 20.

- `scripts/monomir-preload.rb` is the translator started before the frontend, by a build that does not start the backend
  worker (a first build, or one with no cache directory). It loads the scripts while mrustc runs, waits for one request,
  answers when the IR is written and ends. If it is gone the driver starts the plain process;
  `NFCXX_BACKEND_WORKER=0` never starts it.
- The collector is off in it for a dump under 1 MB, as in a session: medians of 118 ms against 129 for the translation.
- The parts are written by a process each (`MonomirParallel.each`).

Seven alternated builds, the scripts swapped in place, the programs byte for byte the same (rustc: a median of 200 ms):

| First build | Before | After |
| --- | ---: | ---: |
| New cache directory | 498 to 584 ms, median 540 | 442 to 483 ms, median 453 |
| No cache directory | 387 to 472 ms, median 437 | 333 to 402 ms, median 372 |

(A comparison from a git worktree is not fair: the compiled helper's stamp is not fresh there and the build takes the
Ruby one.)

## Around the stages of a first build

The driver's own trace of a first build with a new cache directory (about 390 ms): the first digest of the toolchain and
the library 47 ms, the frontend 48, the translator 94, the SSA step 110, the preparation of the background run 10, the
link 40.

- With a cache directory that nothing has filled the lookup cannot hit, so the frontend runs beside it
  (`frontend_start`), in a directory of its own: the lookup of a program with modules looks for `prog.mir`.
- The background run that fills the function caches starts after the link, which had shared the cores with it, and takes
  over the build's directory where it had copied the IR and the assembly out of it (`warm_start`).

Eight alternated builds: 343 to 428 ms, a median of 380, against 418 to 511 and 430 before (rustc: 189).

Tried on the SSA step, and not kept:

- Part 0 starting its share of the bytes with the statics that only it has: the slowest part took 567 million
  instructions where it took 573.
- The runtime of the helpers at `-O3`, with `-march=native` and with a profile of the translator's run: 90 to 104 ms of CPU
  for a part in each, and 96 to 102 as it is. The profile of the helper is flat (the first function, malloc's, has 3%).

## Around the stages of an edit

A standalone edit's trace (a leaf function of `speed.rs -O`, about 205 ms): the lookup 18 to 27 ms, the frontend 50, the
translator 36 and the SSA step 18 in the build's worker, the assembler 7, the link 40. An edit of `main` adds about 75, as
`main` is the largest function: 45 to 50 ms and 75 to 83 for the two stages, with a flat profile.

- A source that is newer than the program is an edit, so the frontend and the worker start beside the lookup
  (`frontend_start`). When it hits after all, a file that was only touched or an edit taken back, `frontend_stop` ends them.
- A build's own worker does not compact its heap, which is for the builds that a session's worker has to come.

Eleven alternated edits of each kind (rustc: about 170 ms), medians: a leaf function 185 ms against 206, `main` 268 against
289. A hit takes 46 ms as before, touched or not.

Tried on the link and not kept: calling mold without `cc` (3.5 ms), and the library's 20 objects linked into one with their
34,568 sections merged into 19 (4 ms, or 5.5 without the local symbols), as more than half of mold's time is not their
reading. `--gc-sections` takes 8 ms more and one thread 15.

## A session's first build, and large edits

A session's first build took 865 ms where a standalone one takes 360: it went through the session's worker, one Ruby
process, and so did every build of a session with no cache directory. With nothing to restore (`session_leave` in
`scripts/mrustc-monomir.sh`: no cache directory, or one that no build has filled) a session's build now goes as a standalone
one does, with the compiled SSA step on the module's parts, and then gives the worker the dump to learn (`session_learn`), so
that the next build finds the memo. `speed.rs -O`, medians of four: the first build 390 ms (869), a build of a session without
a cache 290-300 ms (555-580). The SSA step in Ruby (`NFCXX_PATHB_SSA_BUILD_BACKEND=ruby`) keeps the worker.

An edit of a large function spends its time in the SSA step, where the compiled helper takes about 45 ms for the 60 KB of
`main` and the worker's Ruby 75. `scripts/pathb-ssa-apart.rb` therefore runs the helper from the worker when the functions left
to convert are 32 KB or more. The helper has no hooks for the assembly cache, so `--keep=FILE` tells it which names the restored
functions refer to (its prune keeps them), and `PathbAsmCache` appends their text and stores the new entries afterwards. Leaving
the unreachable definitions out before the helper and passing `--no-prune` is not the same: the prune runs again after the
optimizer, which removes references. A build's own worker also no longer forks for its one request. Standalone, alternating
with the scripts before: an edit of `main` 227 ms (255; 261 with the fork).

`tests/mrustc/run-asm-cache.sh` converts the same module with both and compares the entries byte for byte (the module must be
the same: QBE numbers its labels over it); `run-session.py` checks which builds are the worker's.

## The memo outside a session

A standalone edit scanned the whole dump and computed every type's and static's lines again, though all but the edited
function was as before. The build's own worker now reads the memo's state from the cache (`mrustc/memo/`, one file for a
source and its flags, 1.2 MB for `speed.rs`), which takes 4 ms while the frontend still runs. The state is made after the
build has ended, by a process of its own (`scripts/monomir-memo-learn.rb`): the worker translates in its own process, so
its globals, and the values it took from the last state, are no longer the dump's alone. The first build's background run
leaves a state too. The file begins with a digest of the translator's scripts (their stat stamps) and Ruby's version, and one of
its content: with any other translator, or when it is damaged, nothing is known and the build computes everything.
`NFCXX_SESSION_MEMO=0` turns this off as well, and the cache log's `mrustc-backend` line ends in `memo` when a state was read.

A key made of all type records was hashed again for each static: it is now one digest (`MonomirMemo.scan_key`). The entries
of the assembly cache that the translator has read and checked are not read again by the SSA step in the same process.

`speed.rs -O`, medians of 15 alternating edits with `NFCXX_SESSION_MEMO=0`: an edit of a leaf function 156 ms (174), of
`main` 190 (207). The translator's part goes from 34 to 15 ms and from 46 to 28.

What an edit still does whole: mrustc's frontend up to the dump, the edited function itself (translated, converted and
assembled from its first statement: about 60 ms for the 60 KB of `main`), and the link (the next section). A trace with bash's `set -x` shows
the last cache request at 14 ms; without the trace it takes 2.5.

## The link of an edit

Relax compiles into the running process: an edit there never links the library. Here each edit linked 13 MB of the library's
objects again, 40 ms with mold (32 without the `cc` command around it), for an object of 40 KB. `scripts/mrustc-relink.rb`
links the library once with a hole, an object that reserves room for a program's: code, data, `.bss`, unwind records and
their entries in the sorted table, dynamic relocations, symbols and their names. An edit's program is a copy of that base
with the object written into the hole:

- The names it refers to are the base's, by a sorted index. A C library function is called through the base's GOT slot for it.
- What the crates take from a program (`main`, the allocator's shims, `panic_impl`) are jumps in the hole; the crates' three data
  words of a program have their places there.
- An instance that the program and a crate both have: the program calls its own and the crates call theirs; data is the crate's.
- The table of the unwind records, the relocations and the symbols end up as a linker would have written them, so unwinding,
  `perf`, a debugger and a backtrace work. The build ID is the object's digest.

The linker still does whatever this is not known to do right: another kind of relocation or section, a thread local, an
executable stack, a name that a library or a crate has as well, a C library function that the base does not import, or more
than there is room for. The cache log says which (`mrustc-relink ok`, or the reason). After the last two, and when there is no
base or its files have changed (the stat stamps of every file that the linker read), a process that starts when the build has
ended makes a base with twice what the program took. `NFCXX_RELINK=0` turns it off. It is only for x86-64 Linux. First builds have
no linker either: "The base that all programs share", below.

The worker copies the base beside the output while `as` runs, so the driver waits for about 3 ms. ext4 writes a file out to the
disk when a rename puts it in another's place, which took 5 ms: the old output is removed first, here and where the cache
restores a program.

`speed.rs -O`, medians of 15 alternating edits with `NFCXX_RELINK=0`: a leaf function 131 ms (158), `main` 172 (196).
`tests/mrustc/run-relink.sh` builds every fixture as an edit and compares it with the linked program, and checks each refusal.

## Starting up, and the frontend's lookups

An edit's first 60 ms were the driver, the frontend and a worker that was not ready when the frontend ended. A profile of each:

- The driver ran `mktemp`, `mkdir` and `mkfifo` one after another before the frontend, 1.3 ms each. One `mkdir` makes the
  directories, and the frontend is started before the helpers.
- The snapshot compiler is a static program, whose start-up code registers `.eh_frame` with the unwinder: that read all of it at
  the start and sorted it at the first throw (the parser's, at the end of the file). It is linked with the sorted table
  (`--eh-frame-hdr`) and registers nothing. An empty program: 8.5 ms to 7.2. Its allocator takes no lock while there is one thread.
- The build's own worker loaded the SSA step before the translator, ran QBE to see whether it has `bsf`, and only then read its
  request, 60 to 66 ms after its start. It now loads the translator first, QBE answers meanwhile, and the SSA step is loaded in
  pieces until the request is there; the rest of it only where it is used (not when the compiled helper does the step).
- The compiled SSA helper ran `uname` for the host's name, which Linux 6.1 and later have in `/proc/sys/kernel`.

In the frontend (`scripts/mrustc-lookups.patch`; the dumps of the 52 programs in `tests/mrustc`, with and without `-O`, are byte
for byte the same):

- The inliner resolved the impl parameters of every callee, a trait lookup, and used them for the few that it inlines. It
  resolves them for those.
- The enumeration after the inlining looked every function up again that the first one had found. It remembers them.
- A symbol was written to a stream piece by piece. It is written to a string.

The instance cache was one file for all programs with the same options, so two that were built in turn dropped each other's
instances: `speed.rs` between builds of `bench/hash.rs` took 79 ms, and takes 48 with a file for each source (64 at most for an
image; a new source starts from the last build's). `speed.rs` alone: 50.7 ms to 46.5 (medians of 40, alternating).

What is left is flat. The compiler's checks of its own MIR (`MIR_Validate`) are 12%, and stay.

## The compiled translator again, and the end of a build

Would the build's worker start faster compiled? Its start is not waited for: it has loaded 11 to 16 ms before its request, and
the frontend takes as long with it starting beside as alone. What counts is the work, and there the translator built with mrbbc
was behind (`speed.rs -O`, no cache, medians: 138 ms, its start of 3 ms included, against 132 for a loaded CRuby). A profile:

- 26 ms were collections, of a heap that the process never needs smaller. `gc_first` of a helper (`scripts/nfcxx-mrbbc.rb`) is the
  MiB allocated before the first one: 128 for the translator, 64 for `pathb-ssa-build`, which runs beside others of its kind.
- A seventh was page faults. The runtime's pool now cuts its chunks from 2 MiB blocks backed by huge pages, once a program has
  used 4 MiB (`POOL_BLOCKS` in `tests/mrbbc/runtime/mrbrt.c`).
- 45 ms are regular expressions, of 643 patterns that take 2.4 ms at most. Left as it is.

The translator: 138 ms to 121; the SSA step, which first builds and large edits run: 190 to 168. The output is the same.

Then the runtime got `fork`, `IO.pipe` and `Marshal` ("Several processes" in `docs/notes/mrbbc-pathb.md`), so the compiled
translator has `scripts/monomir-parallel.rb` in it and lowers in four processes too: 87 ms, against 128 in one and 105 for a
loaded CRuby in four (medians of 25, alternating; ahead of CRuby in 24). A build with no cache directory now uses it
(`translator_compiled` in `scripts/mrustc-monomir.sh`) where it and the compiled SSA step are built and fresh, and starts no
Ruby for the translation: 301 ms to 278 (26 pairs, ahead in 21, the same program). What it refuses, Ruby translates.

The first build with a cache directory does the same now. The compiled translator has the hooks of the function and assembly
caches in it (`scripts/monomir-function-cache.rb`; the driver turns them on by giving it `NFCXX_CACHE`), and leaves the entries
that Ruby would, byte for byte, so either one finds the other's. For that the keys are the digests of a plain form of the
values (`MonomirCacheKey`), not of their `Marshal.dump`: that writes a String met twice as a reference, and which Strings are
one object is not the same in the two. It costs a millisecond. The shares of the processes are the same as well (functions of
one size were in the order the sort left them in). Such a build: 354 ms to 339 (12 pairs, ahead in 11, the same program).

An edit keeps the build's worker, which is Ruby. With everything restored the compiled translator takes 40 ms from its start; the
worker, which has loaded and read the last build's state while the frontend ran, does the translation and the SSA step in 32.
What an edit lacked was something else: `println!("edit {}", 1)` to `println!("edit {}", 2)` in `main` took 350 ms, since the
literal is a static and every key had the statics in it. It takes 127 now (medians of 16).

A build no longer waits for two things at its end. The cache helper answers `link-store` before it copies the linked program: from
the file it has opened, and it keeps the copy only if that file was not written to meanwhile. The build's directory is removed
by a process of its own. An edit of a leaf function: 134 ms to 128 (34 pairs; `rm` is slow on the machine of the measurement).

## A session's builds beside a build's own

A session was no faster than the plain driver: its first build took about 80 ms more and an edit 10 (`speed.rs -O`). Time stamps in both
showed waits, not work:

- The session's Ruby loaded RubyGems (40 ms) and its libraries, looked at the toolchain, then started the driver, which started
  the compiler. The session now starts the compiler itself (`start_frontend`), first of all, and gives the driver a descriptor
  for its status; it runs without RubyGems. The rule for when is the driver's own (`frontend_start`), and a compiler that a hit
  has no use for is ended.
- Its worker loaded beside a first build that does without it. (It starts beside the frontend again, with the compiled files of
  Ruby's cache: "An edit that follows a first build".) It learns that build's dump without an answer, so the next request does not wait.
- The fork of the worker for a build, its first page faults and its exit took 13 ms. The child for the next build is forked
  when the last one has been learned, with the function cache's hooks loaded, and answers through a pipe.
- The worker learned the dump while the driver waited for it to link. It learns after the link.
- A build's directory was copied for the work that goes on after it; that work now takes the directory over.

What an edit in both waited for: the freshness check of the compiled SSA step (asked for while the compiler runs), the loading of the
function cache's hooks and of the cache helper's `tmpdir` (likewise), the loading of the SSA step for the text of one shim
(beside the compiled step), and the start of the compiled step itself. That one is now started before there is an IR
(`PathbSsaApart.prepare`), and reads the names to keep and the IR from pipes.

Two things were real work. `MonomirScalarize.one_way_switches` had a pattern with a back reference, which Ruby cannot match in
linear time, and split every block of `main` into lines: a tenth of an edit's translation. And an IR over 256 KB went to the
parallel SSA step in Ruby even where one function was all of it, which is one process's work: an edit of a `main` of 60
`println!` took 1125 ms in the worker and takes 787 with the compiled step (`PathbSsaApart.lopsided?`).

`speed.rs -O`, an edit of a constant in `main`, 24 edits each, alternating with the scripts before: a session 181 ms (220), the
plain driver 178 (203). A session's first build: 353 ms (489), the plain driver's 350. `compare-speed.py`, where the edit
comes a moment after the first build: a session 169 ms, the plain driver 194, rustc 194, Relax 127.

What an edit of `main` still does whole, in ms: the compiler 50 (flat: trait lookups are 17% and have a dozen callers), the lowering
20, the SSA step and QBE 30 to 35, the assembler 8. Keeping the lowered text of the blocks that an edit left alone would save at most half of the
lowering, since the passes before it and the SSA step see the whole function; not done.

## The compiler's passes, once each

The compiler was 50 ms of an edit, and its profile has no peak: the largest function has 4% of the time. What it had was work whose
answer was known (`scripts/mrustc-passes.patch`):

- The optimiser repeats its thirteen passes until a round changes nothing, so the last round is one that finds nothing. Each
  pass now remembers the state of the function in which it found nothing to do, and is not run again on that. Three passes change a
  function without saying so (which would make another round, and other code): they set `s_quiet_change` there. A build that
  compared the function's text around every pass found those places, and none other in 646 compilations of the tests' programs.
- A lookup tried every impl of a trait with the full matcher. Most differ from the type in the outermost form
  (`certainly_unequal`): 20,639 tests for 1,150 lookups in `speed.rs`.
- The cache of an impl's checked bounds was one per resolver, and most lookups make a new resolver. For types without parameters there is
  now one for the program, from the enumeration on, when no new types are resolved. An impl without bounds is not cached: the text of the
  key cost more than the check.
- The validator ran twice in a row on a monomorphised function, copied types to look for something that is not there, and merged
  the states of variables one at a time (four to a byte, mostly equal).
- The visitors took their callback by value, which copies a `std::function` at every level of a type.
- The enumerator looked up a type that it had visited by its order among all types; types share their data, so the address is enough.

The dumps of the 323 programs of `tests/mrustc` and `tests/mrustc-borrow`, with and without `-O`, are the same bytes as before (five
programs are errors to the compiler, as before), and so are the libraries' files. An edit of `speed.rs`, alternating, 80 each, best quarter: 39.5 ms (45.8), median 43.6 (49.3).
A whole edit, old and new compiler alternating under the same driver, 50 each, best quarter: a session 163 ms (169), the plain driver 175
(180).

Tried without gain: a profile-guided build of the compiler (GCC, trained on twelve of the tests' programs) was as fast as the plain one.

## The base that all programs share

A base (above) was made for each cache directory after its first build, so that build and an edit within the next 0.3 s ran the
linker. But the crates, the linker's arguments and what the crates take from a program were the same for all 50 fixtures: a
base need not depend on a program. There is now one beside the compiler's images (`<MRUSTC_STD>/nfcxx-snapshot/base`;
`NFCXX_RELINK_SHARED` names another place, or none when empty), with a fixed amount of room and a fixed list of C library functions
besides those that the crates import. The first build that finds none makes it when it has ended, whatever its program. What the
shared one refuses is the linker's, and then in the cache directory's own base, which is looked at first.

A build without the backend worker, a first one or one with no cache directory, has the same requests answered by
`mrustc-relink.rb --serve`, which starts beside the frontend: it has read the index and copied the base when the object comes,
and the link is about 10 ms of one process where the linker took 70 on all cores.

## An edit that follows a first build

An edit within 0.1 s of a first build took as long as that build: the directory that says "an edit can restore something" was not
there yet, so it went the first build's way, or the worker of a session was still starting.

- The assembly cache is filled from the compiled helper's output while the driver links. The driver marks that
  (`mrustc/filling`, the process's number), and the worker of an edit waits for that process, 0.4 s at most.
- A session's worker started without Ruby's cache of compiled files: 223 ms where it takes 85. It now starts beside the first
  build's frontend, which costs that build nothing that could be measured.

`speed.rs -O`, medians of 7, alternating with the scripts before, the edit 20 ms after the first build: a session's first build 376 ms
(432) and the edit 196 (484); the plain driver's 352 (403) and 214 (440). `compare-speed.py`, medians of 8, first build and edit:
rustc 224 and 220, Relax 679 (until the program runs) and 140, the plain driver 357 and 201, a session 380 and 188.

## What an edit leaves as it was

An edit of `main` in `speed.rs -O` was 40 ms in the translator, 38 in the SSA step, 10 in the assembler and 6 in the link. A part of
each was work on functions that the edit does not touch, or waiting for something that was known before:

- The translator's passes over the whole module and the keys of the assembly cache gave the same for 50 of 51 functions.
  `MonomirMemo.keep` holds such a value by all that it depends on. Unlike `fetch`, whose values the worker computes when it learns a
  dump, the build itself says what it used (`save_used`, a file that its process writes after its answer), so a pass
  needs no second entry in `monomir_learn`. The state is handed on by the next learning; if the file is not there by then, the
  state before it stays, which is as good for what did not change. `MONOMIR_MEMO_CHECK=1` compares these too.
- `one_way_switches` searched and copied the body for each switch, and now writes it once.
- The assembler reads the restored functions, nine tenths of the text, from a pipe while the edited function is converted
  (`PathbAsmStream`), and the rest at the end: 3 ms of waiting in place of 10. The object has the same symbols with the same sizes, in
  another order. When it fails, the driver assembles the file, which is written as before. `NFCXX_AS_STREAM=0` turns it off; the
  cache log has `mrustc-as streamed`.
- The copy of the link's base is made while the build is compiled, not after: its list of crates is in the dump. A session's worker
  makes it at once, a build's own once it has translated (a second thread took the translator's time there).
- The compiler says when its files are complete (`NFCXX_MRUSTC_DONE_FD`): the end of a process with an image of 260 MB mapped
  took 5 to 7 ms more.
- The state file of the memo had each function's text up to four times and a SHA-256 to find damage: 683 KB for 1.4 MB, and a CRC
  (reading it is 4 ms, not 11).

What is left is the edited function itself. The translator's time on it has no peak, and the compiled SSA step takes 24 ms of
its own, QBE included.

`speed.rs -O`, an edit of `main` 0.2 s after the one before, alternating with the scripts before, 36 each: a session 170 ms (178), best
quarter 164 (173); the plain driver 179 (192), best quarter 175 (187). Right after a first build there is no state yet:
`compare-speed.py`, medians of 8, first build and edit: rustc 223 and 228, Relax 654 (until the program runs) and 143, the plain
driver 346 and 200, a session 397 and 189. The host's times move by more than some of these differences from run to run.

## The assembly that all programs share

Between a fifth and four fifths of the functions in a program's dump are the library's, the same in the next program, and each first build
compiled them again. The assembly cache had the right keys for them already: a function's MIR and what that can reach. Only the version it
kept them under covered the source's path. The back end does not read that, so its keys are now under `asm-context`: the toolchain, the
options and the library, without the path and without where the compiler is (a session names it, the plain driver has the default).

- The store is `<MRUSTC_STD>/nfcxx-snapshot/asm` (`NFCXX_ASM_SHARED` names another place, or none when empty). An entry is looked up in the
  build's cache directory, then there (`PathbAsmEntry`, `scripts/pathb-asm-entry.rb`). A build with a cache directory adds what it compiled,
  but nothing that names an item of the program (`bin` in a mangled name). It takes 8,192 entries for a version and keeps the four versions
  used last. An entry has a checksum, and one that is damaged or gone is compiled.
- The compiled SSA step cannot append restored text, which the Ruby one does for an edit. In a first build the translator writes that text
  itself (`prog.ir.kept`), and it is one more part to assemble and join. What the kept text refers to is not pruned from the parts, and a
  function that is static in its entry is weak there, as in the parts.
- What has an entry is left out before the lowering is shared out to processes, and the limit for doing that is lower then: what is the
  program's own is the larger functions.

First builds with an empty cache directory and a store that only other fixtures filled, against none, alternating, medians: `speed.rs` 247 ms (308; 42 of 66
functions), `strmatch.rs` 257 (345; 56 of 100), `threads.rs` 641 (706; 31 of 258), `hashing.rs` no difference (30 of 164). The first program of
all gains nothing. (A benchmark that copies the store before each build measures that the files are being written out: it
showed no gain at all.)

The same builds showed that a module of more than 1 MiB of IR went to the Ruby SSA step: `NFCXX_SSA_BUILD_MRBBC_MAX` was from the time when the
compiled step took the module whole. It is now the limit of a part, and 8 MiB: `hashing.rs` 0.61 s (1.9), `threads.rs` 0.57 (1.4), and
a program with three kinds of sorts and 5 MiB of IR 1.3 (3.9; a part took 82 MB of memory).

### Filled by the setup

The first build on a machine had an empty store, and made the compiler's image and the library for the link as well: 1.1 s for `speed.rs`,
or more. `scripts/seed-mrustc.rb`, which `scripts/setup-mrustc.sh` runs last when QBE is there (`MRUSTC_SEED=0`: not), builds 21 small programs
with everyday uses of the library: vectors and numbers of the usual types, text, maps, threads, files. That takes about 14 s (22 before
the helpers are compiled), and 0.3 when it was done: a mark in the version's directory says so. After a change of the translator or of its options
the version is another one, and the script can be run again; else builds fill it as they come. Only `-O` is seeded, for the same Ruby
and environment as the build's.

- The programs were not made from the fixtures, and 49% of the functions of 49 fixtures (1,530 of 3,101) come from the seed alone.
- First builds with image and library there, against an empty store, medians of 7, each with its own copy of the seeded store (a build adds its
  program's functions, so the second one would take them): `speed.rs` 223 ms (275), `strmatch.rs` 224 (329), `threads.rs` 492 (597),
  `hashing.rs` 418 (665).
- A source with a macro has no per-function cache, so each is a plain program. Their builds have `NFCXX_CACHE_WARM=0`: they end when the entries
  are stored and prepare nothing for an edit.

`tests/mrustc/run-seed.sh` fills an empty place and builds a program with it.

`tests/mrustc/run-monomir.sh --shared` builds the fixtures one after another as first builds with one store, and
`tests/mrustc/run-shared.sh` checks the rules above.

## What an edit waited for

A trace of an edit of `main` in `speed.rs -O` after all that: the compiled SSA step had everything that it needed except a list of
names, and between the frontend and the backend the driver did two small things in 8 ms.

- The compiled step got the names to keep first, then the IR. The names come from the restored entries, which the worker reads after it has
  translated (9 ms in a session; 20 in a build's own worker, which loads the cache's code then too). It now gets the IR as soon as that is written
  (`PathbSsaApart.begin`) and asks for the names last (`--keep`). What is live without them is not enough to go on: the edited `main` is a
  static function like any other, that only a restored one names. So it converts the functions that are a quarter of the module's text
  or more as well, with what they refer to. That is a guess about time only: the prune after the conversion goes by the names, and drops what
  they do not reach. `tests/mrustc/check-keep.rb` has right and wrong guesses, and names that come late.
- The worker loaded the Ruby SSA step beside the compiled one for one text, `pathb_check`, which `PathbAsmEntry::CHECK` has.
- A build's own worker starts the compiled step while the frontend runs, not with the request. A session's did not have it started for the
  first edit after a first build (7 ms): `session_learn` now says which it is.
- `probe`, whether a dump was compiled before, took its SHA-256 with Ruby's own code, 4 ms per MB, in a process that has OpenSSL's loaded.
  And `mv` was a process, for a rename that the cache helper does (`take`): 10.6 ms from the frontend's end to the request, now 5.

`speed.rs -O`, edits of `main` alternating with the scripts before, 40 each: the plain driver 175 ms (195), best quarter 168 (187); a session
164 (178), best quarter 157 (172). Again an hour later on a faster host, 24 each: 141 (156) and 139 (143). `compare-speed.py`, medians of 8, first
build and edit: rustc 177 and 194, Relax 574 (until the program runs) and 122, the plain driver 246 and 159, a session 257 and 146.

Tried without enough gain: a rehearsal of the translation after a first build, so that the first edit finds what a second one does (5 ms of one
edit, for as much work after each first build as an edit is), and QBE started before its input is there (1 ms). The assembly entries' checksums
are 2 ms with SHA-256; the runtime of the compiled translator, which reads them too, has no CRC.

## What every build lowered again

A split of the translator's time in a first build showed 103 of its 314 ms for `threads.rs` in keys and entries, and 112 functions lowered with the
store filled. An edit of the program lowered the same 112: they never got an entry, for two reasons.

- 81 of them nothing referred to. A restored function has what was inlined in it, so what it called is often named by no one; the translator
  lowered those, the SSA step dropped them, and what is not emitted has no entry. `MonomirNeeded` (`scripts/monomir-function-cache.rb`)
  follows the references from what is always there (statics, exports, the shims with `main`): an entry has a list of its own, a function without one
  the names in its MIR. As the lowering can name more than the MIR, the references of the lowered text are followed too, and what is
  new is lowered then: a function left out by mistake would be a link error otherwise. An entry that nothing names is no longer read or linked.
- The drop of each `Arc` and `Weak` calls `__pathb_fence`, a helper that the SSA step writes into a module that needs it, and a function with a
  helper other than `pathb_check` was not stored. `PathbAsmEntry::HELPERS` has both, and brings those that the restored text calls.

The key of a function has all that it can reach of the module's tables. Each was made of those records themselves: 3.4 MB for 275 keys, of 240 KB
of records. Each name now has a digest of what it reaches, made once from those of the names in its record (`MonomirScope#reach`;
names that reach each other have one digest). `tests/mrustc/check-scope.rb` compares the keys with the plain walk on random modules.

The runtime's SHA-256 uses the processor's instructions where it has them (14 times as fast as the plain loop), and the driver turns libuv's
io_uring off for the translator (3 to 8 ms: it starts a kernel thread, for a few files). The seed programs have threads that return a number.

Medians of 9 first builds and 18 edits, alternating with the scripts before, each with its own store of the seed programs only, `-O`:

| | first build | first edit | edit | rustc |
|---|---|---|---|---|
| `threads.rs` | 511 ms (689) | 252 (459) | 259 (347) | 384 |
| `speed.rs` | 266 (269) | 158 (159) | 152 (156) | 206 |

`speed.rs` is mostly its own `main`, which has to be lowered: its translator takes 10 ms less, which is lost in the noise of a build.

## Copies, and the steps around the translator

`speed.rs` stayed behind rustc because its `main` holds 60% of the text that is lowered. A count of time by pattern in the compiled translator,
and of its page faults, showed what the lowering of that and the reading of the dump paid for:

- A MatchData copied the text it was matched against (`new_match` in `tests/mrbbc/runtime/mrbrt.c`): 29% of the 11,000 page faults of `threads.rs`.
  It shares the bytes now, as a long substring does (`str_part`), and so do its groups, the pieces of `scan` and the subject of a `gsub` or `scan` with
  a block. A write to either String copies first (`tests/mrbbc/lower/regexp_match_shares_subject.rb`).
- A String that had been sliced forgot that it was all ASCII, so each `index` or slice at an offset read the whole dump again. The owner of the
  bytes keeps the answer for all that share them.
- The records of the dump are cut out with substring searches, where the patterns went through each a character at a time to its end
  (`MonomirCut`; `tests/mrustc/check-cut.rb` compares the two on made-up texts and on the dumps of the programs), and the type records are asked for once.
- `scalarize_enums` and `spill_final_borrows` searched the whole function for each candidate, and `clear_sites` walked up the blocks for each use.
  They look in tables made once.
- The lowering in processes had four, of which one had the large function and the others little. There are as many as the largest function allows,
  the first share is lowered by the translator itself, and a child that fails has its share alone lowered again (`tests/mrustc/check-share.rb`).
- The translator's heap is in huge pages where the kernel gives them on request (`GLIBC_TUNABLES`): 1,400 faults in place of 7,000. The SSA step gains
  nothing from that.

Between the translator and the SSA step the driver spent 13 ms: it looked twice whether the same helpers are fresh, asked QBE for an instruction (now
`scripts/setup-qbe.sh` does, once), and ran `cat`, `grep` and `wc` for answers that the translator has. That is under 1 ms.

Medians of 11 first builds and their edits, alternating with the scripts before, as above:

| | first build | first edit | edit | rustc |
|---|---|---|---|---|
| `threads.rs` | 469 ms (539) | 289 (285) | 259 (271) | 425 |
| `speed.rs` | 232 (258) | 167 (166) | 156 (158) | 214 |

An edit does not start the compiled translator, so it is as it was.

## The frontend and the SSA step of a first build

Both profiles are flat (no function above 5%), so what could go was work without a use:

- The frontend (`scripts/mrustc-trace.patch`) prepared its trace messages with tracing off, validated a function's MIR before and after
  the last clean-up and once more as a phase of its own, wrote the name of a type out at each use, and made a resolver, with its
  two dozen language items, for each path that it enumerated. `MRUSTC_MIR_CHECK=pass` or `all` has all the checks. Small blocks of the image
  heap come from their free list inline. The frontend alone, 25 runs alternating, medians: `speed.rs` 35.8 ms (41.1), `threads.rs` 79.8 (89.1).
- The runtime looked for the text of each new string literal among all the literals before it. It has a table by text now (the scan stays on
  32-bit targets): an empty module takes the compiled SSA step 5.5 ms (6.3).
- A module went through the SSA step in parts from 256 KB of IR on, so `speed.rs` (109 KB) was one process beside three idle cores. There is a part for
  each 43 KB now, four at most: 51.7 ms as one, 35.9 as two, and no less as three or four, since its `main` is 60 KB.

The dumps of the 473 programs of `tests/mrustc` and `tests/mrustc-borrow`, with and without `-O`, are as before. (With either compiler a few dumps in ten
thousand name a function of the library with `'#local1` for `'static`, by what the instance cache held: lifetimes have no part in the code.)

Medians of 30 first builds, alternating with the commit before, each with its own store of the seed programs, `-O`:

| | first build | rustc |
|---|---|---|
| `threads.rs` | 406 ms (425) | 316 |
| `speed.rs` | 207 ms (219) | 164 |

Tried and left out: a profile-guided build of the compiler takes 6 to 9% off the frontend and four minutes longer to set up; a static or
fixed-address link of the SSA step gains half a millisecond at most; and the SSA step compiled by itself, through its own optimiser, is up to 5% faster for 100 s of
compiling.

## In CI

The `mrustc` job of `.github/workflows/ci.yml` runs `tests/mrustc/run-all.sh`: every suite of the route, four at a time,
with the output of one that fails (35 suites, under three minutes on four cores). It is an error there when the snapshot
compiler, the session or a compiled helper is missing, where a suite alone would check less. The job runs when a path of
the `mrustc` filter changes and the `build-and-test` gate requires it then; `tests/ci/scope_check.rb` checks that the
filter covers the scripts that the route names and that `run-all.sh` runs every suite of the directory.

The pinned compiler and its library take about ten minutes and 6.7 GB to build. `scripts/ci/trim-mrustc.sh` keeps what
the route uses of them, 66 MB without the debug information, and the job caches that by the pinned tree's inputs; the
session and snapshot compilers are linked from it at each run (9 s).
