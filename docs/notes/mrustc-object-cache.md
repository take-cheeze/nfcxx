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
`mrustc-objects hits=7 misses=1 early=7` counts individually cached functions
only. The early count is the subset of hits restored before MIR translation.
An unchanged source can hit the whole-program object cache first. Unset
`NFCXX_SSA_OBJECT_CACHE` to return to the default backend.

## Boundaries

For self-contained Rust sources, the driver can restore large integer functions
before translating their MIR to Path B. These hits skip translation of the
function body, SSA conversion, optimization, QBE emission and assembly.
The lookup uses the exact MIR header and body together with the source path,
toolchain, options, libraries and backend implementation from the MIR cache.
The index under `$NFCXX_CACHE/mrustc/leaves` uses hard links to the native
objects. A missing entry falls back to translation.

This shortcut accepts a limited set of scalar operations and wrapping integer
intrinsics. It requires a weak exported definition, at least 2048 bytes of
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
It generates eight large integer functions, then changes one function and
the printed revision on each edit. It alternates build order, checks each
executable against rustc and requires at least seven hits and one miss per
edit. Times include compilation and linking. The reference build and program
execution are outside the timed interval.

A final untimed data-only edit must reuse all eight functions and print the
updated string. To compare the original draft in the same run, use a separate
worktree and set `MRUSTC`, `MRUSTC_STD` and `NFCXX_QBE` to absolute paths.

```sh
git worktree add --detach ../nfcxx-original df855e860
NFCXX_LD=lld python3 tests/mrustc/run-object-cache.py --trials 9 \
  --baseline ../nfcxx-original/scripts/mrustc-session.rb
```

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
Keep this feature off by default while measuring QBE startup, object assembly,
and partial linking separately.
