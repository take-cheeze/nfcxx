# Experimental Rust function object cache

On Linux x86-64, use the following command to try native function reuse.
The flag requires a cache directory. It also works with the Linux compiler
session in place of the ordinary driver.

```sh
mkdir -p build
NFCXX_SSA_OBJECT_CACHE=1 NFCXX_CACHE=build/cache NFCXX_CACHE_LOG=build/rust.log \
  scripts/mrustc-monomir.sh tests/mrustc/speed.rs -o build/speed
```

Run the same command after editing the source. A line such as
`mrustc-objects hits=7 misses=1 early=7 qbe=1 as=2` counts individually cached
functions only. The early count is the subset of hits restored before MIR
translation. The trailing fields are milliseconds in that build: `split_qbe`
and `as` are QBE and the assembler for the per-function objects (present only
when one was compiled), `qbe` is the QBE run for the remaining module, and a
following `mrustc-partial N objects Mms` line is the `ld -r` that combines them.
An unchanged source can hit the whole-program object cache first. Unset
`NFCXX_SSA_OBJECT_CACHE` to return to the default backend.

## Boundaries

For self-contained Rust sources, the driver can restore large scalar functions
before translating their MIR to Path B. These hits skip translation of the
function body, SSA conversion, optimization, QBE emission and assembly.
The lookup uses the exact MIR header and body together with the source path,
toolchain, options, libraries and backend implementation from the MIR cache.
The index under `$NFCXX_CACHE/mrustc/leaves` uses hard links to the native
objects. A missing entry falls back to translation.

This shortcut accepts a limited set of integer, boolean, f32 and f64
operations, scalar casts and wrapping integer intrinsics. Hexadecimal floating
literals are included verbatim in the key. It requires a weak exported definition, at least 2048 bytes of
MIR body and no external QBE references apart from the checked-arithmetic
helper. The object supplies that helper as a weak definition when needed.
Code that depends on other functions, global data or aggregate layouts still
goes through translation.

For the remaining module the driver selects exported
functions whose QBE text is at least 2048 bytes and which reference no local
function or data symbol. Small functions, local definitions and shared data
remain in the main object. The cutoff limits the startup cost of running QBE
and the assembler for individual functions. A miss requires both processes.

A cache entry under `$NFCXX_CACHE/mrustc/objects` holds one relocatable ELF object.
Its key covers the function's QBE text, weak binding, module type definitions,
cache implementation, QBE executable and assembler. A change in the type table
can invalidate even unrelated functions. The driver uses `ld -r` to combine
these objects with the remaining module before the usual final link. The
whole-program cache also fingerprints the partial linker.

Other targets, explicit QBE chunking and modules with unsupported assembly
markers use the ordinary backend. The optimization is optional. It adds
work on cold builds and a partial link on edits, so compare times on your own
workload before using it for day-to-day builds.

## Reproduce

After building mrustc, QBE and the [Linux session helper](mrustc-monomir.md#persistent-compiler-session-on-linux),
run the following with rustc and LLD installed.

```sh
NFCXX_LD=lld python3 tests/mrustc/run-object-cache.py --trials 5
```

The test runs two compiler sessions with separate initially empty caches.
It generates eight large integer functions and two floating-point functions,
then changes one integer function and the printed revision on each edit.
It rotates build order, checks each executable against rustc and requires
nine early hits and a miss per edit. Times include compilation and linking. The reference build and program
execution are outside the timed interval.

An untimed data-only edit must reuse all ten functions and print the updated
string. A final change to one f32 constant must invalidate just that function.
The program folds both floating-point results into the checksum by bit pattern.
To compare the original draft in the same run, use a separate
worktree and set `MRUSTC`, `MRUSTC_STD` and `NFCXX_QBE` to absolute paths.

```sh
git worktree add --detach ../nfcxx-original df855e860
NFCXX_LD=lld python3 tests/mrustc/run-object-cache.py --trials 9 \
  --baseline ../nfcxx-original/scripts/mrustc-session.rb
```

## Edits in applications with crate dependencies

On a cache hit the Rust driver now reads optimized SSA and a summary of
the original function's linkage and symbol references. This lets it decide
which functions are reachable before optimization without parsing the
original body again. The second reachability pass still uses optimized SSA.
This change applies to the SSA cache with or without individual objects.

To compare two checkouts after setting up mrustc and QBE, use absolute
paths for the tools and standard library shared by both drivers.

```sh
git worktree add --detach ../rust-before ec25d8566
NFCXX_LD=lld NFCXX_SSA_OBJECT_CACHE=1 MRUSTC_EDIT_TRIALS=3 \
  MRUSTC_BASELINE="$PWD/../rust-before/scripts/mrustc-monomir.sh" \
  tests/realworld/run_mrustc.sh --edits
```

Omit `MRUSTC_BASELINE` to time only the current driver. Each driver gets
its own empty cache and builds the original source once. The harness then
alternates driver order, changes one expression or literal per revision
and checks the entire output after each build. Times include the frontend,
code generation and linking. Dependency preparation and execution are
outside the timer.

Median of three edits per application on shared Linux x86-64 with LLD,
using the experimental object cache in both checkouts.

| Application | Before (ec25d8566) | With SSA summaries | Reduction |
| --- | ---: | ---: | ---: |
| 12-crate batch | 2481 ms | 2248 ms | 9.4% |
| clap | 1998 ms | 1866 ms | 6.6% |
| regex | 2124 ms | 1943 ms | 8.5% |
| serde-json | 2677 ms | 2425 ms | 9.4% |

All 32 executions matched expected output. These are small applications
with prebuilt dependencies. The sample measures edits to the application
only. It does not establish a benefit from enabling object caching or a
change in runtime speed.

## Why applications do not benefit

A later paired run on the same host with the object cache on and off gave
no visible difference for the application edits: clap took 2290 ms with
objects and 2282 ms with the SSA cache alone, and the medians of three edits
for the four applications overlapped between the two modes.

The stats line shows the reason. For clap the object route reuses its
fourteen split functions (`mrustc-objects hits=14 early=0`), but none of them
before MIR translation. The early restore requires a weak exported function
made only of supported scalar operations with no reference beyond the
checked-arithmetic helper. Application and library code mostly calls other
functions, so it rarely qualifies, while the synthetic benchmark is written
with independent integer leaves on purpose. Without early hits the object
route still pays for the split QBE and assembler runs and the partial link
(on clap about 30 ms of QBE and 34 ms of assembly on a cold build, 4 ms for
`ld -r`), so its benefit stays limited to workloads like the benchmark.
Widening the accepted operations and references is what would let real
code hit early.

## Results after moving the lookup earlier

In one paired run on a shared Linux x86-64 host, each edit reused seven
functions before MIR translation. All builds matched rustc. Each mode used
a separate cache. The test rotated build order and excluded the first build
from the edit median.

| Mode | First build (one sample) | Median of nine edits |
| --- | ---: | ---: |
| SSA cache | 1361 ms | 1318 ms |
| Original object cache (`df855e860`) | 1582 ms | 1353 ms |
| Earlier object lookup | 1366 ms | 1139 ms |

Median edit time fell 16% relative to the original draft and 14% relative
to the SSA cache. This synthetic workload is favorable to integer leaf
reuse. These results do not establish a gain for general Rust programs.

## Original draft measurements

On a shared Linux x86-64 machine, every edit reused seven of eight objects.
Both modes matched rustc on every revision. Median edit times varied between
runs, including a change in which mode finished first.

| Base revision | Edit pairs | SSA cache | SSA and object caches |
| --- | ---: | ---: | ---: |
| `ee6b63973` | 5 | 2184 ms | 2507 ms |
| `917b1fddc` | 7 | 1820 ms | 1717 ms |

Both modes in each run used the same base and LLD. The second base includes
the whole-program MIR cache. Use `--trials 7` for the second workload.
Timing differences between rows cannot be attributed to the base change
alone. These runs establish reuse, but do not establish a consistent speedup.

## Where the time goes

The stats line now reports the object route's parts, so they can be read
directly instead of inferred. On `tests/mrustc/run-object-cache.py --trials 5`
(Linux x86-64, LLD), milliseconds, consistent over four runs:

| Build | split QBE | split `as` | QBE of rest | partial `ld -r` |
| --- | ---: | ---: | ---: | ---: |
| Cold (8 misses) | 16 | 13 | 1 | 3 |
| Edit (7 early hits, 1 miss) | 3 | 2 | 1-2 | 2-4 |
| Data-only edit (8 hits) | - | - | 2-3 | 3 |

The eight separate QBE and assembler invocations cost about 29 ms on a cold
build and 5 ms on an edit, and the partial link about 3 ms each time. Those
are small next to the edit-time gain (roughly 100 ms in the same runs), so
most of it comes from not translating, converting to SSA or emitting QBE for
the seven restored bodies, not from these processes. The extra work they add
explains part of the slower cold build. Optimizing them further would move
a few milliseconds; the reuse of the body translation is what matters.
The feature stays off by default until a broader workload shows the gain.
