# Native Path B helpers: speed against CRuby

This note measures the Path B passes that mrbbc compiles to native helpers: `scripts/pathb-ir-opt.rb`,
`scripts/pathb-qbe-emit.rb` and `scripts/pathb-ssa-build` (the last in "pathb-ssa-build and the size cutoffs"). Each is timed as a native helper and under CRuby 3.3, with and without `--yjit`. The inputs
are IR captured from real `./nfcxx --backend=pathb` compiles, and every time includes process startup. The note also
lists the runtime and lowering hot spots that were fixed, and how the driver now picks between the native helper and
CRuby. `scripts/pathb-ldrt.rb` is not covered: mrbbc refuses its `at_exit`, so it does not compile.

## Method

- **Inputs.** Every `tests/cases` case (65 cases) was compiled with `./nfcxx --backend=pathb`. `RUBY` pointed at a
  wrapper that copied each `pathb-ir-opt.rb` input IR and its argv before it exec'd the real ruby. A second run used
  `--emitter=mruby`, with `MRB` pointing at a wrapper that captured the `pathb-qbe-emit.rb` inputs the same way.
  Duplicates were removed, which left 62 inputs for each pass. The largest are 2.4 MB for ir-opt and 1.4 MB for
  qbe-emit. Three larger program IRs were added for qbe-emit:
  - the ir-opt world's own program (5.3 MB);
  - the qbe-emit world's own program (7.1 MB);
  - `eh_libstdcxx_throw` (2.4 MB).
- **Timing.** Each command ran on each input with that input's captured argv. The figure is the best wall time of 3
  runs, process startup included. Outputs were compared byte for byte, plus exit status, against CRuby's, and there
  were no differences.
- **Profiling.** perf is not available on the host. The helpers were profiled with valgrind `--tool=callgrind` and
  with gdb stack sampling. Compiled method numbers were mapped back to Ruby methods through the `mrbbc_def_mode`
  symbols in the lowered IR.
- **Builds.** "Before" is the helper built at 2128af11. "After" is the helper built from this change, with the same
  QBE and the default `MRBBC_VALUE=8` runtime.

## Results

### pathb-ir-opt

| Inputs | Before | After | CRuby | CRuby `--yjit` |
| --- | --- | --- | --- | --- |
| 56 inputs up to 400 KB (total) | 5.84 s | 1.17 s | 3.91 s | 3.92 s |
| median input (about 3.5 KB) | 15 ms | 8 ms | 60 ms | 60 ms |
| 313 KB | 3.30 s | 0.25 s | 0.23 s | 0.22 s |
| 1.52 MB | - | 0.12 s | 0.26 s | 0.27 s |
| 1.74 MB | - | 3.83 s | 1.48 s | 1.60 s |
| 1.89 MB | - | 5.74 s | 2.26 s | 2.39 s |
| 2.37 MB | 55 s to 126 s | 11.79 s | 4.13 s | 4.14 s |

The native helper wins on small inputs because CRuby's startup and the script's load cost about 55 ms, while the native
helper starts in about 1 ms. On large functions with deep inlining, the native helper is slower than CRuby by up to 3x.
That remaining cost is in the runtime, not in the pass (see "Remaining hot spots"). Some 1.5 MB inputs are fast
natively, so the slowdown depends on the shape of the input as well as its size. 512 KiB was the cutoff: every captured
input up to 400 KB was faster natively, and the smallest input that was slower was 1.74 MB. Later runtime work closed
most of that gap, and the cutoff is now 2.5 MiB (see "pathb-ssa-build and the size cutoffs").

### pathb-qbe-emit

| Inputs | Before | After | CRuby | CRuby `--yjit` | mruby interpreter |
| --- | --- | --- | --- | --- | --- |
| 62 captured inputs (total) | 2.62 s | 1.81 s | 4.97 s | 5.03 s | 3.21 s |
| largest captured input (1.4 MB) | - | 0.67 s | 0.64 s | - | - |
| ir-opt program (5.3 MB) | 6.27 s | 3.94 s | 3.12 s | 3.09 s | - |
| qbe-emit program (7.1 MB) | 8.58 s | 4.54 s | 3.80 s | 4.07 s | - |
| `eh_libstdcxx_throw` (2.4 MB) | 0.97 s | 0.66 s | 0.78 s | 0.79 s | - |

The driver runs `pathb-qbe-emit.rb` only with `--emitter=mruby`, and then under the mruby interpreter
(`scripts/mrb.rb`), not CRuby. The native helper beats the interpreter at every captured size, so it gets no size
cutoff.

### End to end

All 65 `tests/cases` cases were compiled with `./nfcxx --backend=pathb` (wall time for the whole set):

| Run | ir-opt under CRuby | Native helpers (default, 512 KiB cutoff) | Native helpers forced for every size |
| --- | --- | --- | --- |
| default emitter | 74.1 s | 62.7 s | 91.4 s |
| `--emitter=mruby` | 67.8 s (interpreter) | 64.4 s | - |

The cases had the same results in every run. Three cases failed before this change and still fail (`reflection_*`),
and five fail with `--emitter=mruby`, also before and after.

## What was fixed

The changes are in the mrbbc runtime (`tests/mrbbc/runtime/mrbrt.c`), the lowerer (`tools/mrbbc/mrb_lower.cpp`) and one
script:

- **Block dispatch.** `mrbbc_user_yield` and `mrbbc_user_call_kw` compared the block or method number against every
  candidate in turn and did not stop at a hit. They now split the range in half until at most 4 candidates are left, and
  each hit returns. This was the largest cost in pathb-ir-opt on big inputs: on the 2.4 MB
  input, which dropped from about 126 s to 12 s.
- **String ASCII check.** A String remembers that it is ASCII-only (`MStr.ascii_len`) until it is next mutated. Before,
  `String#[]`, `size` and the related methods rescanned the bytes on every call. A slice of a String that is not
  ASCII-only now raises NotImplementedError, as the other character-indexed methods already do. Before this change it
  cut at a byte offset.
- **Negative send cache.** A send to an Integer, String, Symbol or other builtin receiver with no user method of that
  name used to look the name up on every call. The send inline cache now records the miss for the receiver's class and
  is invalidated by the method epoch, like a hit.
- **Small-object allocator.** Objects of up to 512 bytes come from per-size free lists carved from 64 KiB chunks,
  instead of malloc and free for every object. ASan builds (`__SANITIZE_ADDRESS__`) and `MRBBC_MALLOC_OBJECTS` keep
  plain malloc.
- **Global variables.** `$name` lookups go through a 64-entry cache keyed by the name's address. Before, every lookup
  scanned the whole global list with strcmp.
- **Frozen string literals.** With `# frozen_string_literal: true`, each literal site now yields the same frozen String
  every time, as in CRuby, instead of a new String per evaluation. `scripts/pathb-ir-opt.rb` now has the magic comment.
  Its output is unchanged under CRuby with `--enable-frozen-string-literal`, checked on all 109 inputs of
  `tests/pathb-ir-opt`.
- **Smaller fast paths:**
  - `is_a?` / `kind_of?` with a class argument skips the general reflection path;
  - `String#getbyte`;
  - `Array#<<`;
  - the frozen check moved out of line (`frozen_error`).

New tests:

- `tests/mrbbc/lower/runtime_fast_paths.rb`: String slices before and after `<<` and `setbyte`, `getbyte` bounds, `<<`
  on Array and String, `is_a?` against classes and modules, a builtin method redefined after its negative cache was
  filled, and globals.
- `tests/mrbbc/lower/fstring_literal_site.rb` (with a `.want`, because mruby ignores the magic comment).
- `tests/mrbbc/lower/rterr/str_slice_after_mutation.rb`.

`tests/driver-mrbbc/run.rb` now compares the native pathb-ir-opt helper with CRuby on every `tests/pathb-ir-opt` input,
with the driver's pass set and with `--inline --sroa`.

## How the driver uses the helpers

`scripts/nfcxx-mrbbc.rb` registers `pathb-ir-opt` and `pathb-qbe-emit`. `scripts/setup-mrbbc-scripts.rb` builds them as
it builds the other helpers. `scripts/pathb-cc.rb` uses them as follows:

- `pathb-ir-opt`:
  - It uses the native helper when the helper is built and fresh and the input is at most `NFCXX_IR_OPT_MRBBC_MAX`
    bytes (default 2621440, 2.5 MiB; it was 524288). Otherwise it runs the script under CRuby.
  - `NFCXX_PATHB_IR_OPT_BACKEND=mrbbc` forces the helper for every size. `=ruby` never uses it.
  - If the helper fails and was not forced, the driver reruns the script under CRuby.
- `pathb-qbe-emit` (`--emitter=mruby` only):
  - It uses the native helper when it is fresh, for both the emit call and the `--append-weak` call. Otherwise it uses
    `scripts/mrb.rb`.
  - If the helper exits with a status other than 0 or 3 and was not forced, the driver reruns the script under the
    interpreter.

- `pathb-ssa-build` (the SSA route, the default emitter):
  - It uses the native helper when the helper is built and fresh and the input is at most `NFCXX_SSA_BUILD_MRBBC_MAX`
    bytes (default 16 MiB; 1 MiB for the merged module of a link). Otherwise it runs `scripts/pathb-ssa-build` under CRuby.
  - A part of a large unit or of a merged module (`--lto-part`) also goes to the helper while 1920 times its size is
    within the free memory, whether or not the CRuby has YJIT. It used to go to a CRuby with YJIT. On a 1.7 MB file of
    mrbbc's whole-world C (eight parts of about 2 MB of IR, CRuby 4.0.6) a part took 0.5 to 1.8 s in the helper against
    1.8 to 2.7 s under CRuby with YJIT, with the same object.
  - `NFCXX_PATHB_SSA_BUILD_BACKEND=mrbbc` forces the helper for every size. `=ruby` never uses it.
  - If the helper exits with a status other than the script's own (0, 3 for a refusal, 5 for `-mno-sse`, 124 for a
    timeout) and was not forced, the driver reruns the script under CRuby.

The helpers take the same argv, stdin, stdout and exit status as the scripts.

## Remaining hot spots

On the large ir-opt inputs, after the fixes, most of the native time is in:

- heap-allocated frames for methods whose locals are captured (`gc_enter_heap`);
- closure objects, about 436 bytes each, allocated for every block call;
- GC mark and sweep, with `memset` of fresh objects;
- constant lookup (`getconst`).

These are runtime design costs rather than local fixes. A chunk-walking sweep that freed pool objects in place was
tried and was slower (16.3 s against 14.5 s on the 2.4 MB input). A larger GC growth factor made no difference.

## String literal comparisons and the allocator

A later pass profiled `scripts/pathb-ssa-structurize.rb` as a native helper. The input was the 1.5 MB SSA text of
`eh_libstdcxx_throw` (the largest SSA input of the `pathb_ssa_structurize` world), and the profiler was callgrind. The
script has `# frozen_string_literal: false`, and its tokenizer compares each character with literals (`c == " "`,
`c == "("`, `text[j] != ")"`). Each such literal made a new String, so the run made 15.3 million objects. 10.5 million of
them were literals that the comparison dropped at once. The allocation (`gc_alloc`, `raw_alloc`, the `memset` of every
object, `new_str_storage`), the sweep of the dead objects, and `binop_rest`, which reached String `==` only after its
Integer and Time tests, took about 60% of the instructions.

The changes:

- **Literal operands of `==` and `!=` (lowering).** When a `STRING` into a temporary register comes right before the `EQ`
  that reads it, the `STRING` emits nothing and the `EQ` calls `mrbbc_eq_strlit`. If the left operand is a String, that
  function compares its bytes with the literal's data. Otherwise it makes the String as before and calls `mrbbc_binop`,
  so a program's own `==` still gets a new, unfrozen String it may keep or change. For a `SEND` of `!=` (which mruby
  emits for `!=`), when the program defines no `!=` and no method by a dynamic name, `mrbbc_str_new_cmp` passes the
  literal's frozen String (one per literal, as `mrbbc_str_new_frozen` makes them) if the left operand is a String.
  Otherwise it passes a new String. String `==` and `!=` compare bytes and keep neither operand, so no program can tell
  the difference. The fusion does not apply when a jump lands on the `EQ`, when a region starts there, or when an
  unboxed Float is in flight. Test: `tests/mrbbc/lower/string_literal_compare.rb`.
- **Allocation fast path.** `gc_alloc` takes a pooled block from its size class's free list, or from the current chunk,
  when no collection is due. It zeroes the block with inline stores instead of calling `memset`. Everything else (a
  collection, a block from malloc, a fresh chunk) is in an out-of-line slow path, so the fast path needs no frame. The
  statistics `gc_total` and `gc_peak` are now brought up to date at each collection and at the report, not at every
  allocation, and the live count per kind is the number allocated minus the number swept. A new String
  (`new_str_storage`) sets every field itself, so only its header is zeroed.
- **Smaller fast paths:**
  - String `==`/`!=` of two Strings at the top of `mrbbc_binop`, with a direct header test (`is_str`) instead of `tag_of`;
  - `String#[]` with an Integer index in `mrbbc_getidx`, before `getidx_full`'s tests of other receivers;
  - `check_mutable` reads the frozen bit from the header;
  - `String#getbyte` in a small `mrbbc_str_one`, with the other methods out of line;
  - a cached constant in a small `mrbbc_getconst`;
  - the boxing of a large Integer out of line, so that `int_value` inlines;
  - a mixed hash for the table of frozen literals (the literals' data items are a few bytes apart, so the low address
    bits collided).

Instructions (callgrind) went from 7.66 G to 3.53 G for pathb-ssa-structurize on the 1.5 MB SSA, and from 3.92 G to
3.35 G for pathb-qbe-emit on `tests/pathb-ir/eh_libstdcxx_throw.ir`. Wall times are the best of 3, interleaved, on the
same machine, with process startup included. "Before" is the helper built from the parent commit. Every output was
byte-identical to CRuby's.

| Script | Input | Before | After | CRuby 4.0 (YJIT) |
| --- | --- | --- | --- | --- |
| pathb-ssa-structurize | `eh_libstdcxx_throw.ssa` (1.5 MB) | 1.18 s | 0.56 s | 1.16 s |
| pathb-qbe-emit | `tests/pathb-ir/eh_libstdcxx_throw.ir` (2.4 MB) | 0.35 s | 0.33 s | 0.59 s |
| pathb-borrowck | `tests/pathb-ir/eh_libstdcxx_throw.ir` | 0.20 s | 0.15 s | 0.36 s |
| pathb-wgsl-emit | `tests/pathb-ir/eh_libstdcxx_throw.ir` | 0.41 s | 0.28 s | 0.45 s |
| llvm-to-pathb | the world's `bench.ll` (4.5 MB) | 2.90 s | 1.71 s | 3.16 s |

The native worlds (`SCRIPT_WORLD_BACKEND=mrbbc tests/bc2cpp/run_<world>.sh`) still pass with every case unchanged.
Their own benchmark is one run each, so these figures are noisier than the table above (mrbbc / CRuby):

| World | Before | After |
| --- | --- | --- |
| pathb_ssa_structurize | 1.37 s / 1.28 s | 0.64 s / 1.24 s |
| pathb_qbe_emit | 0.42 s / 0.72 s | 0.34 s / 0.64 s |
| pathb_borrowck | 0.21 s / 0.46 s | 0.16 s / 0.45 s |
| pathb_wgsl_emit | 0.45 s / 0.61 s | 0.30 s / 0.63 s |
| llvm_to_pathb | 3.65 s / 3.47 s | 2.18 s / 3.73 s |

What is left in pathb-qbe-emit's profile is the method call path (`mrbbc_method_enter_bind`, `mrbbc_bind`,
`check_arity`, the inline cache lookup, and the nil fill of each frame), Array growth through `realloc`, and `is_a?`.
Each is a few percent.

## The sweep, String sizes and more fast paths (pathb-ssa)

A later pass profiled `scripts/pathb-ssa.rb` as a native helper (`build/mrbbc-scripts/pathb-ssa`) on
`tests/pathb-ir/eh_libstdcxx_throw.ir`. Callgrind counted 7.45 G instructions. The top self costs were `mrbbc_binop`,
`gc_collect`, `str_one_rest` (`String#include?`), `mrbbc_str_new_frozen` and the 1-byte Strings of the tokenizer's `s[i]`.
The script has `# frozen_string_literal: true`, so its `c == "("` did not take the fused comparison of the earlier pass
(that one was for `STRING` only). Wall-clock timing inside the collector showed that the sweep alone took 0.63 s of the
run's 1.9 s, far more than its instruction count suggests. The sweep walked one linked list of every object, so it waited
for one cache miss per object.

Every step below was measured with the same script revision, lowered once and linked with each runtime. The output was
byte-identical with CRuby's each time.

| Change | Instructions (G) | Effect |
| --- | --- | --- |
| before | 7.45 | |
| `==` of a frozen literal fused like a plain one (`mrbbc_eq_fstrlit`) | 7.21 | |
| fast paths: `String#include?` of a String, `Array#include?`, `value_eq` of two Strings or two small Integers, `!` and `size`/`length` of a String or an Array in `mrbbc_send0`; `str_search` finds the first byte with `memchr` | 6.77 | |
| `tag_of` always inlined (GCC kept an out-of-line copy) | 6.70 | |
| a heap frame is nil-filled once, not three times (`gc_alloc` zeroes it, and a zero value is nil in every layout) | 6.64 | |
| `String#===` of a String (`when "x"`) and `is_a?` of a String or an Array, ahead of the general tests | 6.38 | |
| `mrbbc_send0`'s fast paths in a small frame (`send0_full` for the rest) | 6.34 | |
| the sweep over 16 lists (below) | 6.48 | sweep 0.63 s to 0.18 s |
| a frozen literal's String kept in a static cell per site (`mrbbc_fstr_lit`, as a Float literal's box) | 6.31 | |
| a hit of the send inline cache in `mrbbc_find_ic`'s own small frame; the short String's allocation and `==` of a literal without a frame | 6.13 | |
| a String's inline buffer sized to its length (below) | 6.24 | 1.02 GB to 0.86 GB allocated, 14 to 13 collections |

- **The sweep.** Every object is on one of `GC_LANES` (16) lists, chosen by the object count when it is allocated. The
  sweep advances each list by one object in turn and prefetches each next header, so 16 cache misses are in flight instead
  of one. With 4 lists the sweep took 0.31 s, with 8 0.23 s, with 16 0.18 s and with 32 0.16 s. Prefetching the values of
  an Array or a frame before marking them did not make the mark phase (0.13 s) faster, so it was left out.
- **String sizes.** `MStr` ends in a flexible array: a String shorter than 40 bytes keeps them inline, in as many bytes as
  its 16-byte block has room for. The 1-byte String of `s[i]` takes a 64-byte block instead of 96. A String that grows past
  its inline capacity moves to a buffer of its own, as before.
- **Frozen literals.** `c == "("` under `# frozen_string_literal: true` calls `mrbbc_eq_fstrlit`. A left operand that is not
  a String gets the literal's frozen String, as the `FSTRING` would have made it. In the word layouts, any other `FSTRING`
  reads the literal's String from a zeroed static cell of the site and calls the runtime only the first time.

Wall times are the best of 7 interleaved runs, with process startup included. The machine was shared with other jobs, so
the absolute times are noisy. Both helpers were built from the same script revisions: "before" with the lowerer and runtime
of the parent commit, "after" with this change. CRuby is 3.3.6 without YJIT.

| Helper | Input | Before | After | CRuby |
| --- | --- | --- | --- | --- |
| pathb-ssa | `tests/pathb-ir/eh_libstdcxx_throw.ir` | 2.02 s (7.45 G instructions) | 1.38 s (6.24 G) | 2.34 s |
| pathb-qbe-emit | `tests/pathb-ir/eh_libstdcxx_throw.ir` | 0.52 s (3.36 G) | 0.46 s (3.16 G) | 1.03 s |

pathb-ssa's peak RSS went from 396 MB to 367 MB (CRuby's is 78 MB). What is left in its profile: the collector (mark and
sweep, about 0.3 s), the allocation of the 1-byte Strings, `is_a?` (`mrbbc_reflect`), and the method call path.
## Interpolation, operator lookups and send caches

A later pass profiled five native helpers with callgrind: pathb-qbe-emit, pathb-ssa, pathb-c-emit, pathb-ir-opt and
pathb-ssa-structurize. The inputs were real ones:

- `tests/pathb-ir/eh_libstdcxx_throw.ir` (2.4 MB) and `thread_local_init.ir` (2.4 MB);
- `eval_order_calls.ir` (ir-opt `--inline`);
- the mrbbc-lowered IR of `scripts/pathb-qbe-emit.rb` (11.6 MB) and of `scripts/pathb-ir-opt.rb` (8.2 MB);
- the SSA text pathb-ssa writes for `eh_libstdcxx_throw.ir` (1.5 MB).

The large inputs were where the native helpers lost to CRuby. Four causes made most of that gap:

- **The inline send cache never hit.** `emit_find_ic` read the cell at offsets from before `SendIC` gained `argc1` and
  `kw`. It compared the method epoch with the cell's `def` pointer, so every send with a constant count called
  `mrbbc_find_ic`, about 40 instructions per send. The offsets are now right, and the runtime checks them at compile
  time with a negative-size array, as it does for the ivar cell.
- **Interpolation copied the whole String at every part.** `STRCAT` made a new String of the base and the part through
  a malloc'd `Buf`. For an Integer part it also called `send0` and `snprintf`. In pathb-qbe-emit's own IR, that was 16%
  of the instructions: 7.2 million `STRCAT`s at about 700 instructions each. The base register of an interpolation is
  always a fresh literal String: mrbc_rb's `dstr_at` and mruby's codegen both start it with a `STRING`, and no other
  register holds it. So `STRCAT` now appends in place, as mruby's own `OP_STRCAT` does. A String, an Integer, a Symbol
  or nil is appended without making an object; any other part goes through its `to_s`. A frozen base, which no lowered
  program makes, still gets a new String.
- **A top-level operator was looked up on every comparison.** In `binop_rest`, a `==` whose left operand is nil, a
  Symbol or true searched Object's method list for a top-level `def ==`. The search interned the name and walked every
  top-level method of the program. In pathb-ir-opt that was 14% of the instructions (5.3 million searches at about
  1,700 instructions each). The answer is now kept per operator and checked against the method epoch, which every def,
  removal, include and collection bumps.
- **Frozen literals went through a hash table.** Under `# frozen_string_literal: true`, every `FSTRING` probed the table
  of frozen literals: 33 million probes in pathb-ir-opt on the 2.4 MB input. In a word layout, each site now keeps its
  String in a zeroed cell (`FSTRING_IC`, `mrbbc_str_new_frozen_ic`). After the first evaluation, the site is a load and
  a test. The table still roots the String, and the collector does not move it.

Smaller fast paths, each in a small frame without roots or message buffers:

- `String#<<` of a String in the same encoding onto a mutable String;
- `Array#<<` (a header test, with growth out of line);
- `is_a?` of a String or an Array, whose only ancestor classes are its class, Object and BasicObject;
- `Array#[]` of a small Integer index, `x[0]`, and `Hash#[]` of a Hash without a program subclass, in `mrbbc_getidx`;
- `===` of a `case`/`when` with a class, String, Symbol, Integer or nil, ahead of the Set, Array, Range and Regexp tests;
- `Array#include?` ahead of `is_set`, and `value_eq` of two Strings first.

Instructions (callgrind, process start included) and CPU time (user and system, the best of 5). "Before" is the parent
commit (9081d413c) and "after" is this change. CRuby is 4.0.6 with `--yjit`. The machine was shared with other builds,
with a load average of 3 to 9 on 4 cores, so the times vary by 10 to 20% between runs. The instruction counts do not.
Every output was byte-identical to CRuby's, and so was every exit status.

| Helper | Input | CRuby + YJIT | Before | After | Instructions before / after |
| --- | --- | --- | --- | --- | --- |
| pathb-qbe-emit | pathb-qbe-emit's IR (11.6 MB) | 3.50 s | 4.02 s | 2.87 s | 31.4 G / 24.2 G (\*) |
| pathb-qbe-emit | `eh_libstdcxx_throw.ir` | 0.60 s | 0.34 s | 0.28 s | 3.13 G / 2.73 G |
| pathb-c-emit | pathb-ir-opt's IR (8.2 MB) | 2.50 s | 2.16 s | 1.93 s | - |
| pathb-ssa | `eh_libstdcxx_throw.ir` | 1.39 s | 0.99 to 1.20 s | 1.03 to 1.32 s | 7.90 G / 6.90 G |
| pathb-ssa | `thread_local_init.ir` | 1.26 s | 0.87 to 1.10 s | 0.87 to 1.10 s | - |
| pathb-ir-opt `--inline --sroa --forward` | `eh_libstdcxx_throw.ir` | 3.95 s | 8.54 s | 4.77 s | 67.1 G (\*) / - |
| pathb-ir-opt `--inline` | `eval_order_calls.ir` | 0.68 s | 0.86 s | 0.63 s | 8.34 G / 6.72 G |
| pathb-ssa-structurize | `eh_libstdcxx_throw.ssa` (1.5 MB) | 1.09 s | 0.45 s | 0.39 s | 3.17 G / 2.93 G |

(\*) "Before" here is measured at 764d25537, two commits earlier, which differs from 9081d413c only in its lowering of
typed methods and its fill of nil words.

The pathb-ssa times went up and down with the load. Its instruction count fell by 12%.

pathb-ir-opt on the 2.4 MB input is still slower than CRuby. What is left in its profile, and in pathb-qbe-emit's, is
mostly the method call path:

- the frame's nil fill, `mrbbc_frame_link` and `mrbbc_method_enter_bind`;
- the `mrbbc_unwinding` check after each call;
- `mrbbc_gc_enter` in the runtime's functions that keep roots;
- `is_a?` against program classes (a walk of the superclass chain);
- the lowered code's loads and stores of the frame's registers, which QBE cannot keep in registers because the
  collector scans the frame;
- the collector itself, at 2 to 6%.

Tests: `tests/mrbbc/lower/runtime_hot_paths.rb` checks interpolation of every kind of part, `<<` onto itself, `is_a?`,
`case`/`when`, `include?`, `[]`, and a top-level `def ==` defined after comparisons that found none.

## pathb-ssa-build and the size cutoffs

`scripts/pathb-ssa-build` is the SSA route of `scripts/pathb-cc.rb`, the default emitter: it reads the IR, converts it
to SSA (`pathb-ssa.rb`), runs the e-graph pass, emits QBE IL, and runs QBE. It took about 2.1 s of a 3.5 s
`eh_exception_ptr` compile under CRuby. It is now the `pathb-ssa-build` helper in `scripts/nfcxx-mrbbc.rb`, built from
its libraries in load order and the script itself, so the stamp and `--cache-key` cover all of them.

### What it took to compile

The lowering refused, or the runtime got wrong, a few things the script used:

- **Script changes** (the output under CRuby is unchanged):
  - `flatten(1)` of the startup list became `flat_map`;
  - the `(pointer 4)` check reads the first line of the text it already reads, instead of `File.open` and `gets`;
  - `RbConfig::CONFIG` (not defined in the closed world) became `pathb_host_config` in `pathb-x87-thunks.rb`, which
    asks `uname` when `RbConfig` is not defined;
  - QBE reads the IL on stdin, instead of from a file in `Dir.mktmpdir`;
  - the chunk tag of a split unit is FNV-1a of the file name, instead of `Digest::MD5`. The tag only has to be the same
    from run to run and differ between files.
- **Lowering** (`tools/mrbbc/mrb_lower.cpp`): a send of `lines` with no arguments falls back to the builtin
  `String#lines` when the receiver has no program method of that name. Before, a program that defined any method
  `lines` (`pathb-ssa-qbe.rb` has `attr_reader :lines`) got NoMethodError on a String.
- **Runtime** (`tests/mrbbc/runtime/mrbrt.c`, `mrbrt_gem_pack.c`):
  - `zero?`, `positive?`, `negative?` and `nonzero?` of a Bignum;
  - `unpack("m")` and `unpack("m0")` (base64; `m0` is strict and raises ArgumentError "invalid base64" as CRuby does).
- **Build** (`bc2cpp/tools/script_world/mrbbc_build.rb`): a source without the `.rb` extension is passed with
  `--input=ruby`.

Speed fixes in the runtime for this program:

- `case x when SomeClass` called the general reflection path for each `===`. A class receiver of `===` now goes straight
  to the `is_a?` path, and `is_a?` finds the class of a String, Array, Integer, Symbol or nil from the builtin class table.
- Sends to a class or module receiver (`Foo.bar`, including top-level methods called that way) now fill the send inline
  cache. Before, every such send searched the singleton chain.
- Hash keys: a String key's code is computed 8 bytes at a time, and a Symbol key's code is its symbol number.

On the 1.0 MB input of `eh_exception_ptr`, callgrind counted 14.70 G instructions before these and 13.76 G after.

### Results

The inputs were captured from `NFCXX_BACKEND=pathb tests/run.sh` (72 inputs each, one per case and stage) and from
`tests/realworld/run_json.sh` (nlohmann/json's test unit). Every output (the `-o` file, stdout, stderr and status) was
byte-identical between the helper and CRuby 4.0. The times are wall time with startup, on a shared 4-core machine.

| pathb-ssa-build input | CRuby 4.0 | Native | RSS CRuby / native |
| --- | --- | --- | --- |
| 68 inputs under 100 KB (total) | 7.2 s | 1.9 s | - |
| 243 KB | 0.30 s | 0.23 s | - |
| 654 KB | 0.65 s | 0.60 s | - |
| 1.0 MB (`eh_exception_ptr`) | 1.7 s | 1.7 s to 1.9 s | 67 MB / 222 MB |
| 1.4 MB (`eh_libstdcxx_throw`) | 5.2 s | 6.1 s to 7.0 s | 236 MB / 852 MB |
| 30.6 MB (nlohmann/json) | 24.8 s | 33.1 s | 703 MB / 3263 MB |

| pathb-ir-opt input | CRuby 4.0 | Native | RSS CRuby / native |
| --- | --- | --- | --- |
| 61 inputs under 100 KB (total) | 3.87 s | 0.44 s | - |
| 9 inputs from 1 MB to 2.4 MB (total) | 6.51 s | 5.07 s | - |
| 1.74 MB | 0.81 s | 0.68 s | 70 MB / 273 MB |
| 1.89 MB | 1.32 s | 1.16 s | 116 MB / 392 MB |
| 2.37 MB (`eh_libstdcxx_throw`) | 2.28 s | 2.39 s | 131 MB / 564 MB |
| 28.5 MB (nlohmann/json) | 21.9 s | 24.1 s | 453 MB / 3795 MB |

Both helpers win clearly on small inputs, where CRuby's startup and load dominate. On large inputs they are slower than
CRuby and use 3 to 8 times its memory. The time goes to the same runtime costs as in "Remaining hot spots" (sends,
allocation and GC), plus, in pathb-ssa-build, string building in the emitter and hash lookups. The memory comes from the
collector's growth policy: the next collection waits until 3 times the live bytes have been allocated
(`GC_GROWTH_PERCENT`), so the peak heap is about 4 times the live data.

### The cutoffs

The old 512 KiB cutoff for pathb-ir-opt was a speed cutoff, not a correctness gap: the native helper gave the same
output at every size, but it was up to 3 times slower than CRuby on large, inlining-heavy inputs. After the runtime work
since then, every captured input up to 2.4 MB is at most 5% slower natively, and most are much faster. So the default is
now 2.5 MiB. The nlohmann/json unit (28.5 MB) is still about 10% slower and needs 3.8 GB, so larger inputs stay on
CRuby.

pathb-ssa-build was faster natively up to about 700 KB, about even with CRuby at 1.0 MB, and slower from 1.4 MB. After more
runtime work it is faster at every size, so its default cutoff is 16 MiB, for the memory (1 MiB for the merged module of a link, whose
script forks). It is built to collect after 150 percent of the live bytes. `nfcast_nodes.cpp`'s IR after the passes (20.8 MB):

| | Time | Peak memory |
| --- | ---: | ---: |
| CRuby 3.3 | 12.7 s | 224 MB |
| native, 300 percent (the runtime's default) | 10.3 s | 996 MB |
| native, 150 percent | 11.0 s | 665 MB |
| native, 4-byte values, 300 percent | 10.9 s | 741 MB |
| native, 4-byte values, 150 percent | 13.0 s | 537 MB |
| native, 4-byte values, 50 percent (as pathb-ir-flat) | 17.6 s | 338 MB |

The driver generates a unit of this size in 8 parts, and compiles it in 7.6 s instead of 8.6 s. `NFCXX_IR_OPT_MRBBC_MAX` and `NFCXX_SSA_BUILD_MRBBC_MAX` change the cutoffs.
`NFCXX_PATHB_*_BACKEND=mrbbc` forces the helper at every size.

Removing the cutoffs needs a faster runtime on large programs and a smaller heap. A collector that grows the threshold
less once the heap is large would cut the memory, at the cost of more collections. Separately, `count_atoms` in
`pathb-ssa.rb` reruns a full use count after each round of dead-code removal (about 12% of the native instructions on
the 1.4 MB input); a worklist would help under CRuby too.

### End to end

`NFCXX_BACKEND=pathb tests/run.sh` (72 cases, all passing in every run). "Before" is
`NFCXX_PATHB_SSA_BUILD_BACKEND=ruby NFCXX_IR_OPT_MRBBC_MAX=524288`, which is how the driver ran before this change.
Runs were interleaved; the machine was shared, so the wall times are noisy, and the CPU time is the steadier figure.

| Run | Wall | User CPU |
| --- | --- | --- |
| before, round 1 | 59.1 s | 37.9 s |
| after, round 1 | 44.5 s | 34.8 s |
| before, round 2 | 45.0 s | 37.9 s |
| after, round 2 | 41.5 s | 34.2 s |

Single compiles with `./nfcxx` (best of 5):

| Case | Before | After |
| --- | --- | --- |
| `eh_exception_ptr` | 3.48 s | 3.50 s |
| `eh_libstdcxx_throw` | 7.70 s | 8.37 s |

`eh_libstdcxx_throw` is slower because its 2.37 MB ir-opt input is now native, where it is at par or slightly slower
and uses 564 MB. Its 1.4 MB SSA input stays on CRuby. The suite as a whole is faster, because most units are small.

## Type tests, core constants and object keys (pathb-ssa-build on Rust IR)

The input is the 565 KB IR of `tests/mrustc/speed.rs -O` from the monomir route. A perf profile of the helper put 13%
of the time in lowered code and the rest in the runtime: allocation and collection about a quarter, Hash lookups 9%,
dispatch 7%, and `mrbbc_reflect` alone 5%. The SSA passes walk s-expressions and ask `x.is_a?(Array)`,
`x.is_a?(String)` and `x.is_a?(Ref)` 3.2 million times in the run, each a runtime call after a lookup of the constant
by name.

- ISA_INLINE and CORE_CONSTS (`docs/notes/mrbbc-pathb.md`) decide the test against a core class inline and read core
  constants from a global. `mrbbc_reflect_u` went from 3,204,469 calls to 603,596 (the tests against program classes
  and Integer), and the constant lookups left the profile.
- callgrind: 3,405 M instructions before, 2,991 M after (12% fewer), with the same assembly output. Wall time on a
  shared 4-core host was about 520 ms before and 466 ms after in the quieter of two interleaved rounds.
- A Hash with a key that had no code (an instance, a Struct value, a class) turned its index off and walked its keys on
  every lookup. Those keys now have codes that follow `key_eql`. It does not show in this helper, whose keys are Strings
  and Arrays, but 20,000 inserts and lookups by instance and by Struct value went from 51.8 s to 0.04 s.

A second round on the same input, 2,991 M to 2,856 M instructions (16% below the start):

- CORE_FIRST: explicit-receiver sends that went through the lookup fell from 850,269 to 383,305 a run. `f.call` on a
  closure was 246,465 of them and `x.size` on an Array 174,518, each because the program defines a method of the name
  somewhere else. The rest are readers of Struct members and attributes on program objects.
- `when "text"`: a String's `===` of a String compared through `regex_send_full` and `mrbbc_binop` (432,381 times). It is
  now a comparison of the bytes in `mrbbc_regex_send`.
- A program global was read through `mrbbc_getglobal`, which tests the name against the runtime's own globals first
  (seven `strcmp` calls, 251,469 reads of one global). The lowering knows a plain name and calls `mrbbc_getglobal_plain`.
- An instance variable site's cache is keyed by the object, so reading `@op` of one object after another missed every
  time and looked the name up in the symbol table (284,365 of 286,557 reads). The cell now keeps the name's symbol and
  its slot in the last class's layout, checked against each object's class.

A third round, 2,856 M to 2,796 M instructions (18% below the start): TOP_DIRECT binds the calls between top-level
functions (the sends bound direct went from 1,254 to 2,075), and CALL_INLINE then lowers `head(x)` in place at 312 of
its 378 call sites. It was called 712,325 times a run, each with a ten-register frame for three lines.

A fourth round took the items that profile listed, 2,796 M to 2,432 M instructions (29% below the start):

- `Hash#delete` dropped the Hash's index, and the next lookup computed a code for every key again: 9,535 deletes cost
  596,450 of the 683,740 codes computed in a run. The index now keeps each key's code (32 bits, after its slots), so a
  delete places the remaining keys again without reading them, and so does an index that grows.
- A lookup with a String, Symbol or small Integer key computes its code and compares in place, in the index and in the
  scan of a small Hash (1,078,223 lookups, 56% with String keys).
- A block's frame is entered inline, as ENTER_INLINE does a method's: `mrbbc_gc_enter` was called 1,762,330 times.
- `when Array`, `when String` and `when Hash` are ISA_INLINE's test on the argument, and a program object is of none of
  the three, inline, in `is_a?` too (while no class sits under BasicObject alone). The runtime's `is_a?` reads a
  program object's class first and answers a Struct class's test of any other value at once.
  `mrbbc_reflect` went from 1,047,449 calls to 552,586.

Then 2,432 M to 2,405 M: a block with only required parameters binds its arguments in place when it is given as many
(`mrbbc_bind` went from 1,884,018 calls to 112,908), and CORE_FIRST also holds at a send whose value a Float operator
reads (the site asks only a program method's branch for an unboxed Float), which was `x.size` on an Array 148,074 times.

Over the series the helper went from 3,405 M to 2,405 M instructions on this input (29% fewer) with the same assembly.
`perf stat` over nine runs on the shared host gave 633 ms of CPU time for the helper as it was and 516 ms now.

What is left is spread thin. By inclusive instructions: Hash lookups 9% (about half of them scans of a Hash under 16
keys), String allocation 5.5%, `Hash#[]=` 4.9% (the lookup, a copy of an unfrozen String key, and growth), the generic
operator 3.9% (`==` of Arrays and mixed values, with two Rational tests a call), zero-argument builtins that
`mrbbc_send0` does not answer in place 3.1%, iteration setup 2.6%, and the lookups of Struct member readers 2%
(393,170 a run). malloc and free are about 7% and the collector 5%.

The earlier list, before these rounds, by inclusive instructions: Hash indexing through `mrbbc_getidx` (7%, about 390
instructions a call with the key's code and comparison), `mrbbc_binop` (4%), `mrbbc_regex_send` (3.9%, half of it
`when SomeClass`), `mrbbc_hash_has_key` (3.9%), self sends through an inline cache (`mrbbc_find_ic_self`, 3.6%, 850,269
calls), `mrbbc_gc_enter` (3.4%) and `mrbbc_it_begin` (3.2%).

## Reproducing

1. Build the helpers: `ruby scripts/setup-mrbbc-scripts.rb --all`. The binaries go to `build/mrbbc-scripts/`.
2. Capture inputs. Point `RUBY` (for ir-opt) or `MRB` (for qbe-emit, with `--emitter=mruby`) at a wrapper script that
   copies the last argument (the IR file) and the other arguments to a capture directory, then runs
   `exec ruby "$@"`. With the wrapper in place, compile the cases with `./nfcxx --backend=pathb`.
3. Time each input with its captured argv. For example:

   ```sh
   for f in cap/*.ir; do
     args=$(cat "${f%.ir}.args")
     /usr/bin/time -f "%e native" build/mrbbc-scripts/pathb-ir-opt $args "$f" >/dev/null
     /usr/bin/time -f "%e cruby" ruby scripts/pathb-ir-opt.rb $args "$f" >/dev/null
   done
   ```

   Take the best of several runs and compare the outputs.
