# mrustc's monomorphised MIR as a Rust frontend (design)

Status: **native QBE route implemented; library crates too.** `scripts/mrustc-monomir.sh` lowers mrustc's
`-C codegen-type=monomir` output through `scripts/monomir-to-pathb.rb`, Path B IR and QBE (the SSA route,
`scripts/pathb-ssa-build`). The program and its reachable generic functions use this route; the remaining crate
functions link against mrustc's gcc-built objects. With `MRUSTC_MONOMIR_OWN=1` every function of the dump is
translated (static), so the standard library code the program reaches runs through QBE too. The [C route](mrustc-frontend.md) documents the earlier cproc pipeline.

Run `scripts/setup-mrustc.sh` to build Rust 1.90.0. Setup replays the changes from
`take-cheeze/mrustc` at `6c360afd` on `thepowersgang/mrustc` at `a183c7b4`. It then applies the inline metadata and
field layout changes through `faadb37e`, followed by `scripts/mrustc-inline.patch`,
`scripts/mrustc-reader.patch`, `scripts/mrustc-frontend.patch`, `scripts/mrustc-instances.patch`
([mrustc-speed.md](mrustc-speed.md)), `scripts/mrustc-borrow-facts.patch` (the borrow checker's facts in
the dump, off unless `MRUSTC_MMIR_BORROW_FACTS` is set: [mrustc-borrowck.md](mrustc-borrowck.md)) and `scripts/mrustc-drops.patch`
(drops of partly moved enums and Boxes, drop flags of functions inlined in loops, and `r = &mut *r`: same note). The reader takes single bytes directly from its current block
and uses the existing checked refill path on a block boundary. Setup verifies the
resulting Git tree before checkout. This keeps the fork's scope markers for borrow checking and adds support
for bounds such as `Iterator<Item = impl AsRef<[u8]>>`. The compiler and library must be rebuilt
together because upstream changed how it serializes MIR string literals. To use another build, set
`MRUSTC` to its compiler and `MRUSTC_STD` to its matching `output-1.90.0` directory.

### Native SSA helper

After QBE setup, run `bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=pathb-ssa-build`
to compile the SSA stage through mrbbc, Path B and QBE. The driver uses the executable when its
stamp is fresh and the IR, or each part of it in a first build, fits `NFCXX_SSA_BUILD_MRBBC_MAX` (default 8 MiB). It falls back to
Ruby if the helper is missing, stale or fails. Set `NFCXX_PATHB_SSA_BUILD_BACKEND=ruby` to
compare against Ruby or `mrbbc` to require the executable regardless of size. Builds with
active per-function cache hooks always use Ruby for SSA. The MIR translator continues to
use Ruby's bytecode cache in either mode.

For IR of at least 256 KiB with enough uncached work, the Ruby SSA driver can distribute function optimization
across up to four processes on systems with fork. Set `NFCXX_SSA_JOBS=1` for serial
execution or choose a different process limit. Cached functions bypass optimization.
The parent retains module order and handles pruning, layout and QBE emission.

### Iterator loops

After monomorphisation the inliner considers small functions with up to 20 blocks and a budget of
56 statements. Intrinsics and direct calls whose continuation diverges do not add to that cost.
One other direct call may cost 12 statements if a conditional branch can skip it and rejoin at its
continuation. This lets a vector push inline while growth stays out of line. For monomir the same budget
also covers a call in one arm of an initial two-way switch, or an entry call whose result
the continuation switches on in a wrapper of at most eight blocks. This exposes both
`HashMap::entry` and `Entry::or_insert` at their call site. A visible
`#[inline(never)]` prevents post-monomorphisation expansion. Only the monomir backend requests the
extra field records, since the C backend already defines those types.

A separate monomir rule covers lookup functions with at most 24 blocks, 64 statements and
exactly two direct calls besides intrinsics. The first call must feed a two-way switch
immediately. One arm calls the fallback, and both paths must jump to the same return block.
For hashbrown this brings the lookup into the caller while keeping the reserve helper out of line.

Before lowering to Path B, `scripts/monomir-scalarize.rb` recognizes a two-arm enum whose constructors
flow straight to a move and switch. The move can be shared or repeated on both incoming edges.
For a single integer or shared integer reference with simple reads, each constructor transfers
control directly to its arm. The payload stays in a scalar local. Reference drops are preserved.
Other uses, including address escapes, keep the aggregate.

When a block constructs a known variant before jumping to a move and a two-way switch,
the lowerer can copy the move and an optional integer default onto that edge and jump
directly to the matching arm. The original switch remains available to other predecessors.

For functions with up to 256 blocks, the lowerer can defer a local's initial clear to its first
use block. It checks that the block cannot execute twice and that all other uses follow it through
unique incoming edges. This keeps clears of panic-only buffers off successful paths. An integer
array whose first use at the clear site is a complete literal of other locals or arguments needs
no initial clear. The same holds for an integer transmuted into a full array of equal size.
For enums with a direct tag at offset zero and no drop glue, the lowerer follows all paths up to
the first use. It omits the initial clear only if every such path starts with a full constructor
or a copy of the same type. Borrow checking uses the original MIR.
For aligned locals of 8 to 64 bytes with a tag at offset zero, one word store
writes the little-endian tag (one to eight bytes) and zeroes its padding.
The remaining complete words use aligned stores instead of a memset call.
When a record copied from a distinct local starts at byte eight, only the complete words it
overwrites can skip clearing. Partial words and unused variant space still get cleared.

The lowerer tracks upper bounds on unsigned integers through
constant masks, remainders, right shifts, casts and copies. It can replace
a comparison proven true or omit a mask that preserves all possible bits.
A direct comparison can tighten the bound on its true edge. At joins,
only facts present on every incoming edge survive, using the largest upper
bound. Unseen predecessors, calls and indirect writes end the proof.

For a little-endian transmute to a private byte array, an upper bound can
prove that high bytes are zero. The defining block must dominate all reads,
and each read must have a constant index. Consecutive wrapping products
can then combine modulo the accumulator width when the intervening XOR,
addition or subtraction uses zero and no intermediate value escapes.
Run `ruby tests/mrustc/check-bounds.rb` and `ruby tests/mrustc/check-bytes.rb`
to exercise these rules and their fallbacks.

In functions of up to 16 blocks, an entry load from a shared reference to an
integer-only record can replace later reads of the same field. The pass
requires a private, single-assignment temporary. It rejects mutable inputs
for the record and calls other than wrapping arithmetic. Run
`ruby tests/mrustc/check-loads.rb` to check these restrictions.

For enum returns larger than 16 bytes, the lowerer can construct each
variant directly in the result buffer. Each return must immediately follow
its constructor, and all parameters and payload operands must be scalars.
Run `ruby tests/mrustc/check-copies.rb` to check the fallbacks.

For a pair of equal integer types such as a range, the lowerer can reuse the pair and its
mutable reference as two scalar locals. It checks all uses for field reads and an in-place
increment of the first field. An escaping reference or a destructor keeps the pair intact.
This lets SSA keep a constant upper bound out of the loop.

When the only borrow of an integer occurs after a loop, the lowerer can keep the value in SSA
until the borrow. It checks that no subsequent path reads the original local or repeats the borrow.
For straight-line code it also folds an indexed array of consecutive unsigned words into an addition
when a remainder proves the index is in bounds. This leaves the enclosing function's inlining
policy unchanged.

For aggregate results the lowerer combines adjacent full-size copies through the private return
temporary. When the source is a matching write-only local with no escaping address, the function
can construct the value directly in its result buffer.

### Closure calls and byte loops

For a mutable closure with a single integer or boolean argument, the lowerer can
resolve a local trait object through the method relocation at its vtable field offset.
It checks the receiver, argument tuple and result types before inlining. When the
object goes directly to a helper as the last argument, the lowerer makes a private
copy of that helper for the known table. Other callers retain dynamic dispatch.
The closure body must fit within 8 KiB of MIR and use simple control flow.
When a closure holds a shared reference and reborrows a nested environment
containing another shared reference, the private copy can take the two
references directly. This requires a local, unescaped environment and
read-only capture projections. The pointee loads remain inside the closure.
Run `ruby tests/mrustc/check-captures.rb` to check the split and its fallbacks.

If a caller immediately matches the result of a private specialization,
the lowerer may inline its control flow. Each return must construct a
known variant. After the original cleanup, the constructor can jump to
its matching arm. Parameters can be scalars, shared references or
single-field records holding a shared reference. The private specialization
is limited to 64 blocks and 24 KiB of MIR.

The consumer may itself return a drop-free enum through a shared return
block. When two constructors feed that block and the caller immediately
switches on the result, the lowerer can inline one such wrapper per caller
(up to 96 blocks and 32 KiB). It keeps flag updates and reference drops
when threading enum moves. Run `ruby tests/mrustc/check-inline.rb` and
`ruby tests/mrustc/check-scalarize.rb` to check the control-flow mapping.

For unconditional record cleanup, the lowerer can call a destructor and
its field destructors directly in the order recorded by the compiler.
Expansion stops after three layers and falls back to the original glue
above four calls. Conditional field drops, enum glue and unrecognized
bodies keep their original calls. Run `ruby tests/mrustc/check-drops.rb`
to check ordering and fallbacks.

The byte-loop pass matches the pinned library's inlined slice iterator, including
its end pointer, unit stride and nonescaping temporaries. For a local array of
two to eight bytes and a short loop body ending in a call, it emits one copy per
element with a constant index. A different iterator implementation, runtime length
or stride leaves the loop intact. Both passes run only for code generation.

For a matching sum over a slice of `u64`, the lowerer checks that at least
256 bytes remain before processing 32 elements in order. Short slices and
remaining elements use the original loop. The pass handles one sum per function
and skips loops with externally used temporaries or alternate entries into the step.

For a unit-stride range pushed into a `Vec<u64>`, the lowerer matches the
inlined range step, capacity check, growth call and element store. It writes
32 consecutive values only when the range and the original spare capacity
both cover the batch. A push that grows the vector follows the original
single-element path, so allocation sizes and growth points stay unchanged.

A switch immediately following a known enum move can jump to the selected arm.
Branches on a freshly negated boolean can swap successors while keeping the
assignment for later uses. For nonzero `u64` and 64-bit `usize` trailing-zero
counts, the driver probes the selected code generator for the nonzero bit scan
`xbsf`, which `tools/pathb-cg` has for x86-64. Without it, and for other targets, they isolate the low bit and index
a 64-byte de Bruijn table.
In this fallback, when a count is cast to `usize` and divided by eight, a separate table returns
the byte index directly. This requires single-use temporaries and a single
predecessor for the division. The zero-inclusive intrinsic keeps its original lowering.

Passing `-O` to `scripts/mrustc-monomir.sh` enables the existing QBE vectorizer
(`-V`). In read-only loops an indexed address may use a global symbol
directly, including after inlining. Floating-point reassociation stays off
for Rust. For a slice of u32 values combined with an invariant key by XOR,
OR or AND and then masked and summed into u64, the translator can accumulate
256 elements in u32 before widening. This requires a constant mask at most
0xffffff so even the largest subtotal fits. The original loop handles the tail.

On amd64 SysV the straight-line pass recognizes two integer
patterns inside blocks with arbitrary surrounding control flow.

* Packed zero detection on 8-, 16- and 32-bit fields uses SSE2 with the
  original 64-bit subtraction. A borrow from a zero field can set the
  next field's bit, so an independent equality comparison would change
  the mask. The load width and order of probes stay unchanged.
* Runs of adjacent 64-bit stores whose values form an arithmetic progression
  use two lanes per store. All consumed adds must be private to the run.
  An intervening memory operation ends the run and an odd tail stays scalar.

Run `tests/vectorize/packed.sh` after rebuilding QBE to check these patterns.
The per-function object cache separates scalar and vectorized builds.

An unchecked negation of a pointer index can use a negative element scale
when the offset is its only use and the negation is its sole predecessor.
Record cleanup can skip a destructor that only prepares and drops a slice
of primitive values. Field cleanup still runs in order, including allocation
release. Run `ruby tests/mrustc/check-offset.rb` and
`ruby tests/mrustc/check-alloc.rb` for the eligibility checks.

A two-way enum dispatcher may forward an empty variant to a callback with
a unit tuple. The lowerer verifies the arm, result moves and unwind path
before calling the callback directly on a known incoming edge. Other edges
keep the original dispatcher. The same rule applies to user-defined enums
and to the default closure used by `format!`.

Run `ruby tests/mrustc/check-loops.rb` after setup to check the emitted IR and the
fallbacks for missing vtable entries, mismatched lengths and non-unit strides.

Run `ruby tests/mrustc/check-scalarize.rb` to check the rewrite and its fallback cases.
Run `COMPARE_RUSTC=1 tests/mrustc/bench/run.sh` with Linux perf access to compare retired user
instructions for optimized binaries. Each program runs three times and every result is checked.
The installed rustc may use a different standard library version.

### Faster repeat builds

For per-function native code reuse on Linux x86-64, see the [experimental object cache](mrustc-object-cache.md).

Use the same local cache options as the nfcxx driver. For example, run this twice.

```sh
scripts/mrustc-monomir.sh --cache=build/cache --cache-log=build/rust-cache.log \
  tests/mrustc/vec_sum.rs -o build/vec_sum
```

`NFCXX_CACHE` and `NFCXX_CACHE_LOG` provide the same settings. Caching is opt-in. For a
self-contained source, a hit skips mrustc, MIR translation, QBE and assembly. The key includes
source and compiler contents, compile arguments, Rust library metadata and backend tools.
After editing a self-contained source, mrustc runs again. If the resulting MIR is
byte-identical to a cached version under the same source path, compiler, libraries,
options and backend tools, the driver restores the object and crate list. For example,
appending a comment can produce a `mrustc miss` followed by `mrustc-mir hit` in the log.
The next unchanged build can hit the source cache directly.

For modules, includes, environment macros, external crates and unfamiliar flags, the driver
runs mrustc first and keys the backend object on the emitted MIR and dependency layouts.
The linker always runs using the current crate objects. After a clean build, the
driver rechecks the cache key and saves the link inputs while the linker runs.
It waits for both jobs and returns the linker's exit status. On Linux x86-64 the
driver selects mold when it is installed, else LLD when available. Set `NFCXX_LD=` to keep the system compiler's
default linker or set `NFCXX_LD` to an explicit linker name. Requests to keep intermediates or
report SSA timings bypass the cache. Run `tests/mrustc/run-cache.sh` to check invalidation.

On an object miss for a self-contained source, the translator first runs
whole-module MIR rewrites. Then it looks up individual functions under
`$NFCXX_CACHE/mrustc/lowered`. Each key covers the rewritten function, toolchain,
type layouts, signatures, symbol mappings, drop plans, forwarding decisions
and the declarations in scope. A function introducing array layouts or literal
data is translated again so its declarations are emitted in order. The log
entry `mrustc-lowered hits=49 misses=9` means 49 translations were reused
and nine functions took the normal path. This cache is disabled for library
and borrow-checker translations and for `MRUSTC_MONOMIR_OWN=1`.

The driver also looks up each reachable function in
`$NFCXX_CACHE/mrustc/ssa`. A hit reuses the optimized SSA for the same Path B function,
module layout, Ruby version and optimizer implementation. For example,
`mrustc-ssa hits=107 misses=8` in the cache log means eight functions needed conversion
and optimization. An object hit skips this step entirely. When Ruby's JSON
library is available, the function cache stores nested arrays of normalized
tokens so a hit skips tokenization. Ruby installations without JSON use a
separate cache of textual SSA.

After recomputing reachability, global data and ABI layout, the Ruby backend
can reuse the QBE text of unchanged functions. The key includes optimized SSA,
the current symbol and type tables, exception behavior and emitter settings.
A change from ordinary to thread-local storage invalidates the emitted text
even if the SSA is identical. Functions that register assembly or source
locations go through the emitter. The log entry `mrustc-emission hits=54 misses=1`
counts text reuse. QBE still compiles the resulting module unless the
experimental object cache can supply machine code.

The compiled `pathb-ssa-build` has none of these hooks. When a build with a
cache directory used it because the function cache was still empty, the driver
then fills that cache in the background from a copy of the IR, with the Ruby
helper. The next edit finds the unchanged functions there.

The local cache has no eviction policy. Remove its `mrustc/lowered`,
`mrustc/ssa` and `mrustc/emission` subdirectories to reclaim this storage.

### Starting from a saved library image on Linux x86-64

A fresh mrustc spends most of a small build reading the metadata of core, alloc
and std and binding their paths. `scripts/setup-mrustc.sh` therefore also builds
`bin/mrustc-snapshot` next to `bin/mrustc`, and the driver uses it when `MRUSTC`
is unset. It takes the same command line and writes the same MIR. Its first
compile loads and binds the libraries as usual and then saves the result, the
compiler's heap and globals, to `$MRUSTC_STD/nfcxx-snapshot/<key>.image` from a
background process. Later compiles map that file and start at the parser.
Pages are read as the compile touches them and are private to the process.

```sh
scripts/mrustc-monomir.sh tests/mrustc/hello.rs -o build/hello      # loads the libraries, saves the image
scripts/mrustc-monomir.sh tests/mrustc/hello.rs -o build/hello      # starts from the image
NFCXX_MRUSTC_SNAPSHOT=0 scripts/mrustc-monomir.sh tests/mrustc/hello.rs -o build/hello   # the ordinary compiler
```

No process stays behind, so this also serves builds that are not edits of one
file, such as a test suite. Other settings:

- `NFCXX_MRUSTC_SNAPSHOT_DIR=<dir>` keeps the images elsewhere (an absolute path).
- `NFCXX_MRUSTC_SNAPSHOT_LOG=<file>` appends one line per compile: `restored`,
  `prepared` (this compile loaded the libraries) or `direct` (see below).
- `NFCXX_MRUSTC_SNAPSHOT_WAIT=1` makes the compile wait until the image is written.

An image is about 265 MB for the whole standard library graph. There is one per
library directory, target, set of `MRUSTC_*` variables and binding mode, and a
newer one replaces it. Delete the `nfcxx-snapshot` directory to reclaim the space.

How it stays correct (`scripts/mrustc-snapshot.cpp`):

- The helper is the pinned compiler's own objects, linked statically at fixed
  addresses with an allocator that serves the compiler from one mapping at a
  fixed address. Pointers in the image are therefore valid in every process of
  that executable. `scripts/setup-mrustc-session.sh` builds it and must run
  after each compiler build. The driver ignores a helper older than `bin/mrustc`.
- libc's own allocations (exit handlers, stdio buffers, the vDSO's link map)
  come from a second heap that is never saved. Before writing, the helper scans
  the image for words that point into the used part of that heap or the stack and
  writes nothing if it finds one. (Not the whole 16 GiB reservation: with it, two
  32-bit fields such as `0x7f01:0` were taken for a pointer in about one process
  of a hundred.)
  Padding in the saved objects holds upper halves of old stack addresses
  (`0x7ffc00000000`, or `0x7ffc3f800000` with a float below), so about one
  process in a thousand, whose stack is beside one of these, finds a word that
  is no pointer. The writer then runs the helper again, only to prepare the image,
  with another stack, and that one once more if it is refused too; a real pointer
  is found each time, and nothing is written.
- The image is taken before mrustc reads the real command line: `main` runs once
  with only the library directory and target, stops at the parser, and then runs
  again with the real arguments. A restored process is in the state of that
  second run's start.
- An image records the executable, the state hash of the process at the start
  of `main`, and the device, inode, size and times of every metadata file it
  was built from. A mismatch in any of them, or a short file, means the
  libraries are loaded again and the image is replaced.
- Only command lines of the shape the session accepts start from an image: one
  source, one absolute `-L` directory, `-o`, `--edition`, `-O`, `-g`, `--cfg`,
  `--crate-name`, `--crate-tag`, `--crate-type bin`, `--extern`, `--target` and
  the `-C` values of the driver. Anything else compiles the ordinary way in the
  same process. As in a session, `--extern` binds only core ahead of time,
  since a named crate could replace one of the graph.

Trust the image directory as you trust the library directory: the file is
mapped as compiler state without further checks of its contents.
`tests/mrustc/run-snapshot.sh` compares the MIR with the ordinary compiler's and
checks invalidation, damaged images and diagnostics.

The pinned compiler also carries two frontend patches
(`scripts/mrustc-frontend.patch`). Interned strings keep an ordering value with
gaps, so a new identifier takes a value between its neighbours instead of
renumbering every string of the loaded libraries. The link functions of a
loaded library crate are listed once per crate instead of by a walk over every
module for each enumeration, and the helpers make those lists ahead of time.

### Persistent compiler session on Linux

A session keeps the Ruby backend and the cache helper loaded between builds.
When the snapshot compiler above is built, the session runs it for each build
and starts no compiler parent, so its first build does not wait for the
libraries to load. Otherwise, or with `NFCXX_MRUSTC_SNAPSHOT=0`, it starts the
fork server described below.

Build the optional helpers after `scripts/setup-mrustc.sh`. They use GNU ld's
`--wrap`, `nm` and the pinned compiler's build objects. Rebuild them whenever you
rebuild mrustc. Start a session for one Rust 2021 program with

```sh
scripts/setup-mrustc-session.sh
NFCXX_CACHE=build/cache NFCXX_LD=lld scripts/mrustc-session.rb main.rs -o build/main
```

Omit `NFCXX_LD=lld` if LLD is unavailable. Press Enter for the first build and
again after each edit. Each line requests one build and prints `ok` or `failed`.
Only run the output after `ok`. A failed build may leave the previous binary in
place. End the session with Ctrl-D or close its input pipe.

With `NFCXX_CACHE` set, the session starts one Ruby helper for object lookups,
MIR probes and cache writes. The driver sends requests over a private Unix
socket. The helper still hashes inputs on lookup and rechecks them before
publishing an object. It exits with the session and restarts with the compiler
parent when watched libraries change. Leave `NFCXX_CACHE` unset to skip it.

The parent preloads the serialized Rust metadata for core, alloc and std once.
When all their dependencies resolve to uniquely named crates in the watched
directory, the parent binds the whole standard library graph before forking.
With `--extern` overrides or an incomplete graph, it binds only a dependency-free
core. Children skip the two binding walks only for the exact objects already
bound by the parent. User code still goes through binding on each compile. Run `tests/mrustc/run-monomir.sh --session`
to compile the runtime fixtures as successive edits in a single session.

On a cache miss it forks a child before parsing the current source. Each child
uses private copies of the metadata and runs name resolution, type checking
and MIR generation again. This isolates failed compiles from later edits.
The Linux session child compiles exactly one binary. At teardown it leaves
the bound crate graph for the kernel to reclaim on process exit. Destroying
that graph individually would copy most of the shared metadata pages into
the child just to free them. Output cleanup and the parent process are
unchanged.
The session watches the library directory between requests. After replacing
a dependency, finish writing its files before requesting another build.
Changes to rlib markers, metadata, MIR or objects restart the compiler parent
automatically and the pending build runs against the new libraries. Restart
the session yourself after changing the toolchain or command line.

For a binary with prebuilt dependencies, point `MRUSTC_STD` at a minicargo
output directory containing both the standard library and the dependencies.
For example, after running `tests/realworld/run_mrustc.sh clap` with the
same standard library, try

```sh
std=${MRUSTC_STD:-build/mrustc/src/output-1.90.0}
libs=build/mrustc/realworld/clap/out-$(git hash-object "$std/libstd.rlib.hir")
clap=$(ls "$libs"/libclap-*.rlib | head -1)
MRUSTC_STD="$libs" NFCXX_CACHE=build/cache scripts/mrustc-session.rb \
  tests/realworld/mrustc/clap/src/main.rs -o build/clapapp \
  --crate-name clapapp --crate-type bin --crate-tag 0_1_0 \
  --extern "clap=$clap" --cfg debug_assertions -O
```

These are the supported session flags. Repeat `--extern name=path.rlib`
for additional libraries in that directory. Paths are relative to the
invoking directory. Use the ordinary driver for other editions or options.
Run `python3 tests/mrustc/run-session-crates.py` to check source edits and
replacement of a dependency in a live session.

See [Rust compile and runtime measurements](mrustc-speed.md) for the comparison with Relax and rustc.

### Runtime coverage

Run `tests/mrustc/run-monomir.sh` for the runtime programs. They cover const generic enum
constructors, associated type bounds, ties-to-even rounding, pointer atomics, integer matches,
threads, 128-bit arithmetic, bit intrinsics, string matches, unsized values, enum niches and drop flags.
The suite runs with and without `MRUSTC_MONOMIR_OWN=1`. The floating-point intrinsics use libm's
`roundeven` and `roundevenf` and libgcc's integer-exponent power helpers.

Run real crates with `tests/realworld/run_mrustc.sh [case...]`. The driver reads the dump's `crate` records to find
dependency objects, including crates supplied through `--extern`. The batch, clap, regex and Serde JSON
cases pass. Serde JSON exercises two layout details. A single-variant enum still has a nested
variant record with its own field offsets. An indexed read from a static in another crate needs
the element size, which a direct copy into a typed local supplies when the dependency has no MIR dump.

A type's `#type_id`, which the dump does not have, is the address of
a weak one-byte object `__typeid_<type>` defined by each object naming it, as in mrustc's C. A type whose
symbol is cut (over 128 characters, ending in `$<hash>`) cannot be given the C name; its TypeId is a weak object of
the cut name, so it differs from the C route's.

**Library crates.** `scripts/monomir-lib.sh LIB.rlib.mir -o OUT.o --linkage C_OBJ` translates a library crate's dump
(`mrustc --crate-type rlib -C codegen-type=monomir` writes `LIB.rlib.mir`) with `--lib` (no `main`, allocator shims or
panic globals). `--linkage` takes the C route's object of the same crate: each definition gets the linkage it has there
(global, weak for vtables, local for other crates' inline and generic functions), so the object replaces that one in a
link. A static of another crate read by field gets its type from that crate's dump (`MONOMIR_MIR_PATH`).

**The MMTk binding** (`tools/mmtk-mrbbc/build.sh monomir`, `monomir.sh`): mrustc.sh builds the 82 crates with gcc
while `mrustc/bin/mrustc` records each library crate's arguments; each of the 36 crates the archive links is then
dumped again and goes through `monomir-lib.sh`. 35 of the 36 go through the route (memchr is refused: SIMD). A crate the route refuses (a function `pathb-ssa-build` does not emit,
or a QBE error) keeps its gcc object; the standard library (13 crates) and the glue (allocator shim, panic handler)
stay gcc-built. The archive is `build/mmtk-monomir/libmmtk_mrbbc-monomir.a`. It passes
`MRBBC_MMTK_LIB=<archive> tests/mrbbc/mmtk/run.sh --runtime-only` (8 of 8; gc_test takes about 8 minutes, against
about 1.5 with the gcc build).

Known gaps: SIMD intrinsics (`simd_*`, memchr's vector code) and LLVM intrinsics other than the spin-loop pause are
listed on stderr as not translated: each call aborts, and `--lib` refuses the crate (its gcc object stays); so is an `asm!` with a form that is not translated (docs/notes/inline-asm.md); float-to-integer casts do not saturate; mrustc folds some
constant 128-bit shifts and `reverse_bits` wrongly (the tests go through `black_box`).

The same translator with `--borrow` writes input for nfcxx's borrow checker instead of code
(`scripts/mrustc-borrowck.rb`, see `mrustc-borrowck.md`).

The design below describes the original plan; CIL and unwinding remain future work.

## 1. What mrustc emits (probe, `tests/mrustc/hello.rs`)

`mrustc hello.rs -o hello -L build/mrustc/src/output-1.90.0 --edition 2021 -C codegen-type=monomir` writes `hello.mir`
(243 lines for hello, 10 KB) and an empty `hello`. The file is a text dump of the monomorphised program:

- `crate "...rlib.mir";` lines: one per crate, the `.mir` files that mrustc's standard library build also wrote.
- `type NAME { SIZE n, ALIGN n; off = ty; ... }`: a type with its layout. Offsets are on the fields, and enum
  variants are fields at their offsets with a tag encoding (`@[1, 0] = { "\0...", * =1 }`). This is the layout
  information the translator needs; it is not recomputed from the Rust type.
- `static NAME: TYPE = <encoded literal>`: statics with their initial bytes, including relocations (`{@0+8 = "Hello, world!\n",}`).
- `fn NAME(args): RET { let varN: TY; ... N: { STATEMENTS; TERMINATOR } ... }`: one body per reachable
  monomorphised function. Basic blocks are numbered; terminators are `goto N else M`, `RETURN`, `DIVERGE`, and calls
  with a normal and an unwind target. Statements are `ASSIGN place = rvalue`, with rvalues such as `MAKEDST ADDROF`,
  `ENUM T variant { ... }`, and aggregate literals `{ a, b, c, }: T`.

Only the reachable set is emitted: hello's `main` pulls in `lang_start`, `__print`, the `fmt` runtime and the
closure vtables, and nothing else. Size is not a problem at this scale.

## 2. Why Path B IR as the target

- Path B IR already exists, is nfcxx's own IR, and has two back ends that are tested: the CIL back end
  (`docs/notes/pathb-cil.md`) and the QBE back end (`pathb-qbe`). Lowering MIR to Path B IR reuses both.
- The C route goes through C text, cproc and QBE. A monomir → Path B IR translator skips the C text and cproc
  and gives the same QBE and CIL outputs the C++ front end gets.
- The alternative, a new QBE emitter straight from MIR, would duplicate what Path B's back ends already do.

## 3. Pipeline

```
prog.rs --mrustc -C codegen-type=monomir--> prog.mir (types, statics, fn bodies)
prog.mir --monomir-to-pathb--> prog.pathb IR
prog.pathb --pathb-qbe--> QBE --> as --> object
prog.pathb --pathb-cil--> CIL (later)
```

The translator is a new tool, not a change to mrustc. Its input is the text in section 1; its output is Path B IR.
The C backend is the reference for what each construct has to lower to: `src/trans/codegen_c.cpp` in mrustc is 8,600
lines, and `codegen_mmir.cpp` (the emitter of the text above) is 1,176. The translator needs the lowering the C
backend does, not its text output.

## 4. What the translator must cover

- **Layouts and types:** from the `type` records, not recomputed. Enum tags, niche values (`@[1, 0] = { ... }`) and
  zero-sized types are all in the dump.
- **Statements:** `ASSIGN`, aggregate construction, `ENUM` construction, `ADDROF`/`MAKEDST` (fat pointers),
  casts, binary and unary operators with mrustc's overflow semantics.
- **Terminators:** `goto`, `RETURN`, `DIVERGE`, and calls with unwind edges. The unwind edges are where Path B's
  exception handling (see `pathb-cil.md`) and QBE's lack of unwinding must be settled first; `panic = abort` is the
  first target, which matches what mrustc's own build does.
- **Intrinsics:** mrustc's C backend implements them in C (`codegen_c.cpp` has about 30 intrinsic sites, for example
  the 128-bit `ctlz` helpers). Each one the standard library reaches needs a Path B lowering. The list comes from
  the `CALL` targets in the dump, not from memory.
- **Statics and vtables:** encoded literals with relocations, and vtable statics (hello has three closure vtables).
- **Symbols:** the monomorphised names (`ZRG...`) are mangled by mrustc; the translator keeps them verbatim so the
  C route and this route link the same std.

## 5. Milestones

1. **M0, hello.rs:** the translator handles everything in hello's dump, Path B IR goes through `pathb-qbe`, the
   binary prints `Hello, world!`. Compared with the C route's binary and with rustc's output.
2. **M1, vec_sum and the threads case:** allocation, iterators, `format!`, atomics. These exercise most intrinsics.
3. **M2, the 15 `tests/mrustc` cases** through this route, and then `tests/realworld/run_mrustc.sh` with the
   translator in place of `mrustc-nfcc.sh`.

Each milestone is compared with the C route: same output, same exit code.

## 6. Open questions

- Unwinding: `DIVERGE` and unwind edges need a decision before anything with `panic = unwind` works.
- Which Path B back end runs the std code: QBE for the native binary, CIL for `.NET`, or both. Only QBE is in scope
  for M0.
- Whether the translator reads the `.rlib.mir` files of the other crates too (the std crates), or only the program's
  own dump. hello's dump includes the whole std reachable set, so the answer is probably "the program's dump only".
- Intrinsic coverage: unknown until the translator sees a larger program's dump.
