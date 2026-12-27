# The mrbbc runtime on MMTk (prototype)

Status: **prototype.** `-DMRBBC_GC_MMTK=1` builds the mrbbc runtime (`tests/mrbbc/runtime/mrbrt.c`) with its objects in
[MMTk](https://github.com/mmtk/mmtk-core) (0.33.0) instead of its own mark-and-sweep collector. The binding is
`tools/mmtk-mrbbc` (Rust), built with cargo or with mrustc, nfcxx's Rust front end (section "mrustc"). The default
build is unchanged: the runtime's own collector, which remains the only one for the targets MMTk does not run on
(microcontrollers, 32-bit Arm, the AddressSanitizer build).

```
tools/mmtk-mrbbc/build.sh            # cargo: tools/mmtk-mrbbc/target/release/libmmtk_mrbbc.a
tools/mmtk-mrbbc/build.sh conservative  # with the vo bits a conservative stack scan needs: target/conservative/release/libmmtk_mrbbc.a
tools/mmtk-mrbbc/build.sh mrustc     # mrustc, the monomir route (Path B, QBE): build/mmtk-monomir/libmmtk_mrbbc-monomir.a
tests/mrbbc/mmtk/run.sh              # gc_test, fiber_test (3 stack kinds) at both thresholds, then tests/mrbbc/lower/run.sh
MRBBC_MMTK_BUILD=mrustc tests/mrbbc/mmtk/run.sh   # the same with the mrustc build (MRBBC_MMTK_LIB=<archive>: a built one)
cc -DMRBBC_GC_MMTK=1 ... mrbrt.c prog.o libmmtk_mrbbc.a -lpthread -ldl -lm -latomic
```

## The binding

The runtime keeps its object layout and its tracing code; MMTk owns the memory and the collection. The Lua runtime links
the same binding ([lua54-mmtk.md](lua54-mmtk.md), "One binding, two runtimes"): nothing in its C interface is mrbbc's.

| MMTk asks for | What the runtime gives (mrbrt.c under `MRBBC_GC_MMTK`) |
| --- | --- |
| Allocation | `gc_alloc` bumps the mutator's Immix cursor inline (`mrbbc_mmtk_fast_path` gives the address of the allocator's `BumpPointer{cursor, limit}` in the mutator, and the large-object threshold); past the limit, or with another plan, it calls `mrbbc_mmtk_alloc` (MMTk's `alloc` and `post_alloc` on the one mutator; the large-object space past the plan's `max_non_los_default_alloc_bytes`). Immix's `post_alloc` does nothing without the `vo_bit` feature, so the inline path skips it. Every size is rounded to 16, the alignment the runtime's pools gave. The 16-byte `GCHdr` stays in front of each object; the object's reference is the address just past it, as before (the lowered code reads the kind byte at -4) |
| An object's size | `GCHdr.size`, which under MMTk is the payload's size only: `gc_grow` no longer adds the buffers an object owns to it (they still count for the threshold) |
| Mark bits, the other metadata | On the side (`side_first`/`side_after`): the header's bits stay the runtime's (frozen, multi) |
| Scanning an object | `scan_object_and_trace_edges` calls `mrbbc_mmtk_scan_object`, the runtime's per-kind `traverse`; its `mark_obj` gives each object it finds to MMTk's tracer through a thread-local visitor, so GC workers scan in parallel. No slot type: the values are tagged words, and nothing moves |
| Roots | `scan_roots_in_mutator_thread` calls `mrbbc_mmtk_scan_roots`, the runtime's `mark_roots` (the registered frames, the protected values, the globals, the fibers' contexts), and hands the objects over as pinning roots |
| Objects that are not MMTk's | A Float literal's box and a block record in a C frame are born marked (`mrbbc_flt_lit`, `mrbbc_block_rec`); `mark_obj` skips a marked header, so MMTk never sees them |
| Freeing an object | MMTk has no per-object hook. The runtime's sweep runs in the weak-reference phase (`process_weak_refs` calls `mrbbc_mmtk_weak`, once: the only weak references are WeakRefs, whose targets `free_object` clears, see `mrbbc-weakref.md`), after the transitive closure and before MMTk releases the cells: it walks the list of objects, asks `mrbbc_mmtk_is_live` for each, frees the dead ones' buffers (an Array's items, a Hash's tables, a Regexp, a foreign object's `release`) and unlinks them. Only the kinds that can own a buffer are on that list (`mmtk_kind_frees`: foreign, Hash, Bignum, class, Regexp, MatchData; a String or an Array joins it in `gc_grow`, when it gets its first heap buffer, so the inline ones never do; the header's `listed` bit says which are on it); the others' cells are MMTk's alone. The live counts (`MRBBC_GC_STATS`) come from the scan instead, which counts the objects and bytes it visits. It also moves the epochs of the lookup caches and the escape pools on, and sets the next threshold, as `gc_collect` did |
| Stopping the world | One mutator, the program's thread, which is the one that triggers every collection: it parks in `block_for_gc`, `stop_all_mutators` waits for that, `resume_mutators` lets it go |
| When to collect | The runtime's threshold (the default growth rule, `MRBBC_GC_THRESHOLD`, `mrbbc_gc_set_threshold`) still decides, through `handle_user_collection_request`; MMTk's own trigger (a 4 GiB fixed heap by default) is the backstop. Collections are enabled while the entry runs (`mrbbc_run`, `mrbbc_run_status`), as before |

MMTk's options come from the environment: `MMTK_PLAN` (Immix by default, built with mmtk's `immix_non_moving` feature; the plan must not move objects,
because the runtime's C holds raw pointers: Immix, MarkSweep or NoGC),
`MMTK_THREADS`, `MMTK_GC_TRIGGER` (`DynamicHeapSize:16m,1g`, ...).

The scan runs on GC worker threads, so whatever it calls must not allocate: `object_cls()` (Object, made on first use)
is made before collections are enabled, and an allocation during a scan aborts with "an allocation during a scan of
the collector". A foreign object's `mark` callback (`MForeign.mark`) runs on a worker too.

## Checks

`tests/mrbbc/mmtk/run.sh` (x86-64 Linux, 4 cores):

| Check | cargo build | mrustc build |
| --- | --- | --- |
| `gc_test`, default threshold and `MRBBC_GC_THRESHOLD=1` | ok (43325 collections; about 13 s, against 0.1 s with the runtime's collector) | ok |
| `fiber_test`, heap stacks, guard-page stacks, ucontext; both thresholds | ok (24, 6 and 24 collections by default, 1226 at threshold 1) | ok |
| The lowered programs (`tests/mrbbc/lower/run.sh`, value layout 8) | 724 programs match mruby 4.0, 409 runtime errors match, 58 refused (exit 3), 0 failures (MarkSweep, and Immix with the inline path) | the same (MarkSweep, the crates' C compiled by gcc) |

The mrustc build's crates run with `debug_assertions` (minicargo's default), which is how it found that a GC worker
was started with a null tls (`spawn_gc_thread` now gives each worker the address of a thread-local byte).

## Performance

`tests/mrbbc/mmtk/bench.sh` (run it under `bundle exec`) lowers each program in `tests/mrbbc/mmtk/bench` once, links it
with the runtime's own collector and with MMTk, and prints the best of `MRBBC_BENCH_RUNS` times. On a loaded 4-core
machine, MMTk's time over the runtime's own:

| Program | MarkSweep, a call per allocation | Immix, inline bump | + only buffer-owning kinds on the sweep list | + Strings and Arrays listed at their first heap buffer |
| --- | --- | --- | --- | --- |
| binary_trees | 1.7-1.9x | 1.18x | 1.14x | 1.24x |
| hash_churn | 1.6-1.8x | 1.23x | 1.14x | 1.29x |
| short_arrays | 3.3-4.9x | 1.66x | 1.59x | 0.84x |
| strings | 1.7-2.6x | 1.65x | about 1.6-2.1x | 1.22x |

(Each column was measured on its own run, under different load: compare within a column more than across.)

A call to `mrbbc_mmtk_alloc` costs about 42 ns with Immix and 73-94 ns with MarkSweep (malloc: about 30 ns). Keeping
only the buffer-owning kinds on the sweep list took binary_trees' sweep from about 300 ms to under 0.1 ms. Listing a String or an Array only once it owns a heap buffer did the same for short_arrays and strings. What remains
is the hand-off to the GC workers: a forced collection costs about 1.1-1.4 ms with Immix, against about 0.3 ms with MarkSweep, so
`gc_test` at threshold 1 takes about 50 s.

### Discourse

With `-DMRBBC_GC_CONSERVATIVE=1` (C extensions hold references in C frames) the runtime asks MMTk whether a word of the stack is an object:
the `conservative` build has mmtk's `vo_bit` feature, the inline allocation sets the bit itself, and `mmtk_call` spills the registers
before it hands the stack over. The whole closed world of the pinned Discourse, with its C extensions, runs on it: the 32 probed pages
are CRuby's.

It is not faster there. The two binaries at the same moment on two CPUs each, warm rounds of the 32 pages (2026-12-27, 4 cores, a busy machine):

| | the runtime's own collector | MMTk Immix, 1 GC thread | MMTk Immix, 2 GC threads |
| --- | ---: | ---: | ---: |
| mean round, ms | 405-426 | 515-571 | 473-526 |
| median round, ms | 375-403 | 407-413 | 389-439 |
| one collection, ms | 130-155 | about 265 | about 171 |
| collections in the run | 15 | 26 | 26 |
| settled RSS, MB | 824 | 798 | |

(The first column's means and medians are the ranges over the runs beside the others.) It collects more often because its count of the live bytes leaves the
malloc'd buffers out, and the walk of the objects that own a buffer is serial. Non-moving Immix brings no bump-pointer gain that the pool's
runs do not have already. What could pay is a generational plan (GenImmix, StickyImmix), which needs write barriers (below).

## mrustc

`tools/mmtk-mrbbc/build.sh mrustc` (`monomir.sh`, [mrustc-monomir.md](mrustc-monomir.md), "The MMTk binding") builds the
binding with mrustc through the monomir route: `mrustc.sh` first builds it and its 82 crates (mmtk, crossbeam, rayon's
pieces, bytemuck, sysinfo, the proc macros and the build scripts among them) with mrustc and minicargo
(`scripts/setup-mrustc.sh`), their C by gcc (`MRBBC_MMTK_CC`); then each crate the archive links is dumped as
monomorphised MIR and goes through `monomir-to-pathb.rb`, Path B and QBE in place of its gcc object (35 of 36; the
standard library is the one `setup-mrustc` built, with gcc). The earlier route, mrustc's C compiled by nfcc, is
dropped. mrustc has no staticlib, so the archive is the crates'
`.rlib.o` objects plus the C of a small executable (`mrustc/glue.rs`, without its `main`), which carries the allocator
shim and the panic handler; its own link fails (the runtime's callbacks are missing) and is not needed.

What it took, besides `cargo vendor`:

- **Six source patches** to the vendored crates (`tools/mmtk-mrbbc/mrustc/patches`, with the mrustc gap and a
  reproducer for each): a `$t:ty` fragment as a trait path, `panic!(value)` in edition 2018, an inference miss in
  bytemuck, `[ ]` macro transcribers and a too-shallow repetition in mmtk's `options!`, the attributes before a
  `#[derive]` not given to the derive (`#[repr]` for bytemuck's `NoUninit`), and `{:.*}` precision.
- **A version wrapper** (`mrustc/bin/mrustc`): build scripts (rustversion, version_check) parse `rustc -vV`.
- **mmtk's build script** replaced (`mrustc/mmtk-build.rs`: the `built` crate pulls in git2 and libgit2).
- **One change to mrustc** (`mrustc/compiler/lifetime-warn.patch`, `MRUSTC_LIFETIME_WARN=1`): its lifetime pass takes
  an associated type's lifetime from an argument's borrow instead of its trait's `'static`, and fails on rustc-valid
  code (mmtk hits it twice); with the switch a failed bound is a warning. It is not in the pinned fork yet: apply it
  to `build/mrustc/src` and rebuild `bin/mrustc` (patches/README.md).
- **Fixes to nfcc's Path B** for mrustc's C (each with a `tests/c` test), among them: a function the unit defines under a `__builtin_` name (mrustc's
  `__builtin_ctz64`, `__builtin_clz64`) was called as the library's `ctz64` (`be/nfcxx_ir.c`,
  `tests/c/builtin_name_defined.c`), and a `$` in an external name (mrustc's closures and generics) was escaped to
  `_x24_`, so Path B's objects did not link with gcc's (`scripts/pathb-ssa-qbe.rb`, `tests/c/dollar_ident.c`).
- QBE's loop rotation could leave a compare of two constants, which its instruction selection asserts on. `tools/pathb-cg`
  compiles it (`tests/pathb-cg/cases/rotate-const-cmp.ssa`).
- The mrustc std calls libatomic for 128-bit compare-and-swap: link with `-latomic`.

Status: the monomir archive passes the runtime checks above (8 of 8), about 5x slower than the gcc objects (gc_test
about 8 minutes against 1.5). The Path B fixes above were made for the dropped C route and stay, with their tests.

## What is next

- **The owned buffers.** The sweep walks every object that owns a malloc'd buffer; allocating an Array's items and
  a Hash's tables in MMTk too (mmtk-ruby's route) would remove both the walk and the malloc'd buffers.
- **Objects in a C frame's slot** (`mrbbc_new_stack`, the instances the lowered code keeps when they do not escape) are
  off under MMTk: `new_stack` declines, so the instance is made on the heap. MMTk's tracer takes only its own cells; the
  workers would have to traverse such an object in place, as the runtime's own `mark_obj` does.
- **Moving and generational plans** (moving Immix, GenImmix, StickyImmix) need the C helpers' raw pointers pinned or
  re-read after an allocation, and write barriers in the runtime and in the code `mrb_lower.cpp` emits.
- **The forced collections** of `MRBBC_GC_THRESHOLD=1` cost a hand-off to the GC workers each (about 1.1-1.4 ms with
  Immix on 4 cores), so the stress runs are slow.
