# Native Path B helpers: speed against CRuby

This note measures the Path B passes that mrbbc compiles to native helpers: `scripts/pathb-ir-opt.rb` and
`scripts/pathb-qbe-emit.rb`. Each is timed as a native helper and under CRuby 3.3, with and without `--yjit`. The inputs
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
natively, so the slowdown depends on the shape of the input as well as its size. 512 KiB is the cutoff: every captured
input up to 400 KB was faster natively, and the smallest input that was slower was 1.74 MB.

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
    bytes (default 524288). Otherwise it runs the script under CRuby.
  - `NFCXX_PATHB_IR_OPT_BACKEND=mrbbc` forces the helper for every size. `=ruby` never uses it.
  - If the helper fails and was not forced, the driver reruns the script under CRuby.
- `pathb-qbe-emit` (`--emitter=mruby` only):
  - It uses the native helper when it is fresh, for both the emit call and the `--append-weak` call. Otherwise it uses
    `scripts/mrb.rb`.
  - If the helper exits with a status other than 0 or 3 and was not forced, the driver reruns the script under the
    interpreter.

Both helpers take the same argv, stdin, stdout and exit status as the scripts.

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
