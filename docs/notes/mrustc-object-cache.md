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
`mrustc-objects hits=7 misses=1` counts individually cached functions only.
An unchanged source can hit the whole-program object cache first. Unset
`NFCXX_SSA_OBJECT_CACHE` to return to the default backend.

## Boundaries

The driver still constructs the module and emits QBE input. It selects exported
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

## Initial measurements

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
