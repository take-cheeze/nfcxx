# Path B IR passes (IR to IR)

`scripts/pathb-ir-opt.rb` runs passes on the mid-level IR text of `scripts/pathb-dump --ir`, so every back end that reads that
text can use them. It runs on the mruby subset that the emitters use (`scripts/mrb.rb`).

    scripts/mrb.rb scripts/pathb-ir-opt.rb --inline [--max-depth=N] [--report] FILE.ir > out.ir
    ruby scripts/pathb-ir-opt.rb [--prune-unreachable=SUBSTR] [--strip-eh] [--inline] [--sroa] [--jobs=N] [--forward] FILE.ir

## Inlining (`--inline`)

A statement `(let %D T (call T &"f" ARGS...))` or `(eval (call T &"f" ARGS...))` of a function of the module is replaced by
f's body:

- f's ids become fresh ids of the caller; its slots become caller slots named `NAME.iK` (K counts the inlinings of the module),
  hoisted after the caller's header;
- its parameters are bound to the arguments (the substitution puts the argument operand where the parameter is used);
- its final `(return X)` becomes `(let %D T X)`; the IR grammar allows a bare operand as an RVALUE, and the two emitters evaluate
  one (`tools/pathb-spirv-emit/emit.cpp` and `scripts/pathb-spirv-emit.rb`).

A callee with returns before its end is inlined as a loop that runs once (see "Early returns" below). Refused callees (counted by
`--report`): constructors and destructors, ellipsis parameters, struct or array results, struct or bool parameters, printf,
recursion, goto and label, an early return of a non-scalar, and work-group statics (the emitters key those by their function,
`wgs_layout`). Rounds repeat for nested calls, up to `--max-depth` (default 4, as the device inliner of `pathb-ptx-emit`).

The refusals of by-value structs matter most for SYCL: the kernel lambda takes its `nd_item` by value, so the kernel's frame keeps
that 72-byte copy, and the GPU time per launch does not change with inlining alone. Removing it needs scalar replacement of
aggregates (SROA), which is the next pass.

## Caps (`--max-callee`, `--max-growth`)

Each inlined copy is a full copy of the callee, and the callees grow with each round, so the output can grow by more than 30x
at the default depth (an 8.9 MB unit of libstdc++-heavy code went to 300 MB in 79 s). Two caps bound it:

- `--max-callee=N` (default 150): a callee that costs more than N is refused ("callee over --max-callee"). With
  `--device-module` (a GPU device unit) a callee of up to 1000 is still inlined, past `--max-growth` too, at a call that
  passes the address of one of the caller's local arrays or structs (over 8 bytes; the slot itself, or a let of its bitcast,
  offset or index): only the inlined copy lets the object be scalar-replaced, and out of line it stays in the thread's local
  memory (the PTX emitter inlines the call anyway, so the growth is the IR's, not the code's). llama.cpp's mmq kernels hand
  their accumulator `float sum[64]` to the tile type's vec_dot, a callee of 280 to 560. A callee that itself calls a
  function over `--max-callee` (as the module came in) is not taken: flash attention's `flash_attn_tile_iter` (560 to 610,
  called at two places of the tile kernel, which the emitter keeps one call) grew the dkq256 unit from 12.5M PTX lines to
  20M (`tests/pathb-ir-opt/slot_arg.ir`).
- `--max-growth=F` (default 2.0): once the module has grown to F times its node count on entry, only a callee of at most
  `--max-tiny=N` (default 16, 0 for none) is inlined any more ("module over --max-growth" for the others). An accessor or
  wrapper costs about what its call does, and the first functions of the module must not use the budget up for the later ones.
- `--max-plain-growth=F` (default 0, no limit; `pathb-cc.rb` passes 1.2 without `-flto`; `NFCXX_INLINE_PLAIN_GROWTH`): past F
  times the size on entry, only a tiny callee and a C++ `inline` function or template (`(weak)`) are inlined. A C function
  that the program did not mark is mostly inlined for nothing. On x86-64, text of Lua 5.4: 297.7 KB to 259.9 KB at the same
  speed; of SQLite 3.54: 1,243 KB to 935 KB for 0.6% more instructions (gcc: 1,005 KB).
- `--tiers=A,B` (default 16,40, empty for none): the rounds run in tiers. The first rounds take only callees that cost up to A,
  then up to B, and the last rounds take everything up to `--max-callee`. The small callees (accessors, shared_ptr and
  vector members) are inlined everywhere before the budget goes to the big ones, which the first functions of the module
  would otherwise use up.

The cost weighs each node by what it becomes in code (`--cost=weighted`, the default; `--cost=nodes` counts every node as 1).
Type forms, declarations, constants, casts and address arithmetic cost 0, as do loads and stores of a local slot (promotion makes
them registers) and of the EH stack top (an inlined body shares its caller's frame); a direct call 4 (an indirect one 6), `if` and `switch` 2, `loop` 3,
any other node 1. A callee that is mostly declarations and one call counts for what it emits, not for its form count.

The same unit with both caps: 16 MB, 3740 calls inlined, 3.8 s. 0 turns a cap off. The defaults are not tuned.

Known gap: after inlining, the SSA emitter (scripts/pathb-ssa-qbe.rb) refuses some functions of that unit ("let of $\"__j\""), so
`pathb-cc` falls back to the unoptimized IR for it. The pass is therefore not on by default.

`--big-caller=N` (`pathb-cc.rb` passes 6000; `NFCXX_INLINE_BIG_CALLER`, 0 for no rule): a caller over N nodes, its own size
plus what it has taken in, takes only tiny callees (`--max-tiny`) and those that are always inlined. The back end allocates
registers a function at a time, and a very large function (an interpreter's loop) got slower with each body copied into it;
the measurements are in `docs/notes/pathb-lto.md`, "Large callers". A policy (`--inline-policy`) replaces it.

`--drop-imported=FILE` (`-flto=thin`, `scripts/pathb-lto-thin.rb`): the functions FILE names are copies of other units'
definitions. The inliner does the unit's own calls first, every tier, then the calls of the copies with what is left of the
budget; the copies are not part of the unit's size, nothing is inlined into them, and they are gone after the pass.

`--unit-budgets=FILE` (the merged module of `-flto`; `NFCXX_LTO_UNIT_BUDGETS=0` for none): FILE has a line `UNIT<tab>NAME` for
each function (`0,2<tab>NAME` for an inline function that units 0 and 2 have: it is each one's own). `--max-growth` then holds for each unit's functions by themselves, and the calls inside a unit are done
first, every tier, before those between units. Both options are in `pathb-ir-opt.rb` and in `pathb-ir-flat.rb`.

## A policy per call (`--inline-policy`)

The caps above are one rule for the whole module. `--inline-policy` hands the decision for each call to a policy, so that it can be
learned (`docs/notes/uop-decide.md`, `scripts/uopgen/decide_pathb.rb`) or tried call by call:

    pathb-ir-opt.rb --inline --inline-policy=always|never|FILE [--inline-trace] [--inline-decisions=FILE] [--policy-max-growth=F] IR

- **What the policy decides.** A call the pass could inline and that is not inlined whatever its size. The structural refusals
  (constructors and destructors, recursion, by-value structs, ...), `--max-caller`, and the calls that are always inlined
  (`always_inline`, a static function referred to once, an asm operand that needs a constant) are not put to it. The size caps
  (`--max-callee`, `--max-growth`, `--tiers`, `--max-tiny`) are not applied, and the pass runs one tier.
- **A hard limit.** `--policy-max-growth` (default 4.0): once the module has grown past that many times its size on entry, no call that
  the policy would be asked about is inlined, so a policy cannot blow the module up.
- **One decision per call site.** A declined call is remembered (the statement object, which the rounds keep) and not asked again; the
  calls that a copy brings in are new sites and are put to the policy in the next round.
- **The policy.** `always`, `never`, or a file holding a network: `11 H 2`, then the weights of `w1` (H rows of 11), `b1`, `w2` (2 rows of H)
  and `b2`, all in one run of numbers; the answer is the larger of two outputs (index 1 inlines). It is computed in plain arithmetic (no
  Math library: `tanh` by a range-reduced series), so the pass gives the same answers under CRuby, mruby and the mrbbc build.
  `Pathb.write_policy` of `decide_pathb.rb` writes it from a trained `Decide::Net`.
- **The features** (about 0 to 1, rounded to millionths, so that the trace shows what the network saw): the callee's cost and node count, the
  caller's cost, the module's growth so far, the callee's references, whether it has a loop, how many calls it makes, how many arguments are
  constants, whether a local's address is passed, the round, and whether the callee is static.
- **`--inline-trace`** prints, on stderr, a line `inline-trace<TAB>KEY<TAB>1 or 0<TAB>the 11 features` for each decision. A key is
  `ROUND:CALLER>CALLEE#N`. Without a policy it traces what the caps decide (a `capT:` prefix names the tier): 0 at each call they refuse
  for size, growth or tier, 1 where the call is inlined, so that a policy can be trained on the default's own decisions.
- **`--inline-decisions=FILE`** has lines `KEY<TAB>0|1` that replace the policy's answer for those calls (the key of a trace). The later
  decisions follow from the earlier ones, so a changed answer can change the keys after it.

`tests/pathb-ir-opt/run.sh` checks never and always, the hard limit, the trace, the decisions file, a network file, the default's trace and
the same answers on mruby (`build/mruby-tool`, `scripts/setup-mruby.sh`); `tests/uop/decide/test_decide.rb` that a network written for the
hook makes the decisions of the Ruby network on the several hundred calls of a real unit (`tests/pathb-ir/eval_order_calls.ir`). The
mrbbc native build of the pass was not run here (it needs libuv); the code uses what the file already does and no library.

Size of the two fixed policies over the corpus of `pathb-inline-headroom.md` (the SSA route accepting the unit, else the raw IR): `never`
88.5% of the default's, `always` (within the hard limit) 109.7%; the raw IR 89.5%.

## Lifetime facts of inlined slots (`--scope-facts`)

An inlined body's slots live exactly as long as its statements, but QBE gives each slot a frame offset of its own, so a function
that inlined a dozen callees had a dozen frames. With `--scope-facts` the inliner brackets each copy: `(life-start $"x.iK")` for
every slot it hoists (the callee's slots, the copies of `byval` arguments, the result and done slots of an early return) before
the copy, and `(life-end $"x.iK")` after it (after the `let` that reads the result). `scripts/pathb-cc` passes the flag after
`--inline` when the SSA emitter runs without `--asan` and `--safe-pointers`; `scripts/pathb-ssa-qbe.rb` lays slots whose lifetimes
do not overlap out at one address (`docs/notes/pathb-ssa-qbe.md`, "Frames"). Without the flag the output is as before (the device
emitters do not know the two heads). They are not `decl` and `scope-end`, the source scopes' facts for AddressSanitizer: the e-graph
pass counts a slot named by those as escaping, which costs it its store forwarding. `--strip-leaf-eh` drops the facts of the EH
frames it removes.

## The size of EH frames (`--shrink-eh-frames`)

The front end makes every EH stack entry a slot of one 240-byte struct, because a try block's entry holds a 200-byte `jmp_buf` in its
variant. A function's entry (kind 1: `next`, `kind`, then the region table, the object table, the array table and the saved region
number) ends at byte 42, a noexcept function's (kind 6) at byte 9, and the runtime reads only the fields the compiled code wrote
(`3rd/edg/lib_src/eh.h`). `pathb-ir-opt.rb --shrink-eh-frames` (which `pathb-cc` passes after `--inline`) cuts the size field of such a
slot to the bytes accessed, rounded up to 8: 16 or 48. It follows loads and stores at constant offsets through `offset` and `bitcast`
of the slot's address, the push of the address on `@"__curr_eh_stack_entry"` and the lifetime facts; any other use (the address of the
`jmp_buf` passed to `_setjmp` by a try block, a copy) leaves the slot whole. Of the 715 KB of stack slots in `nfcast_nodes.cpp`'s
objects, 550 KB were EH entries (2292 of them, a function that inlined a few callees has a frame each: `std::vector::emplace_back`
had four, 960 bytes).

## EH frames of functions that cannot throw (`--strip-leaf-eh`)

A function with something to unwind pushes a 240-byte entry on the thread-local EH stack (`docs/notes/pathb-stage3.md`, "C++
exceptions"): kind 6 for a noexcept function or a destructor, kind 1 for one with locals to destroy (set up through a chain of
offsets of the entry's address, with the region table and the saved `__eh_curr_region`), kind 5 for a try block. Only a throw
reads the stack, so when nothing a function calls can let an exception out, the entries it pushes are dead: the pass drops the
slots, the push and pop, the writes of `__eh_curr_region` and every address and load derived from the entry. It runs before the
inliner (the callees copied in are lean) and after it (a function whose calls were all inlined loses the frames of the bodies
copied into it). It leaves a function as it is when any removed register or slot is still read.

What cannot let an exception out (`throwing_functions`): a guarded function (the kind-6 entry makes a throw through it terminate),
a function made of such calls, an atomic builtin, a destructor or operator delete of a function the module does not define
(noexcept unless declared otherwise), a function that never returns (`__assert_fail`, `std::__glibcxx_assert_fail`, `abort`) and a
short list of libc routines (`NOTHROW_EXTERN`; `--nothrow-extern=NAME,NAME` adds a project's own, e.g. `ggml_abort`). An indirect
call and a call of any other function the module does not define can: that is the safe side, and a C function that calls back
into C++ (`qsort` with a comparator that throws) must stay on it (`tests/pathb-qbe/cases/eh_inlined_frames.cpp`, whose output
changes when `qsort` is declared nothrow).

ggml-vulkan.cpp, SmolLM2 decode build (optimised IR, `--prune-unused --strip-leaf-eh --inline`): references to the EH stack
top 98k without the pass at function level only, 47k with calls to guarded functions counted as safe, 5.7k with the cleanup
frames followed through their derived registers and the assertion, delete and destructor names; 113 -> 71 MB of IR; the hot
`ggml_vk_dispatch_pipeline` went from 26 frames to 5. What is left guards real calls: the Vulkan dispatch (indirect),
`operator new`, `__internal_rethrow`, and the try blocks themselves.

Nested guards (an inlined noexcept body inside another noexcept function) are not merged: when the exception would reach the
outer guard instead of the inner one, the runtime unwinds the entries between them first (pass 2 of `__throw`), and with a try
block there it would be caught instead of terminating. Few functions have such a pair (about 10 of 1700 here), so it is left.

### Control flow and tables that constants decide (2026-12-25)

InstantGS's `preprocessAndStepCUDA` kept 154 structs in a 720-byte stack frame; nvcc has none. What made each of them stay, and
what `sroa_function_form` does about it on a device:

- `vec3::operator[]` is a `switch` that returns the address of a member. Once an unrolled loop's counter makes its index a
  constant, `fold_constant_control` leaves only the statements of the case taken: a switch or an if on a constant is the path
  taken, and a loop whose body runs once and breaks (the inliner's return from the middle of a function) is its body.
- `if (!live[k]) continue;` in a `#pragma unroll` loop kept it from being unrolled, so its arrays were indexed by a variable.
  `without_continue` moves what follows the if into the other arm. A `continue` in an arm that may also fall out of the if
  stays (it would need a second copy of the rest).
- A struct zeroed a word at a time (`T x{}`) with a `bool` field: `split_fields` now gives the bool a byte field.
- `const int` parameters of inlined functions were not constants for `cprop_function`.
- Addresses that go through a copy of a register (`let %a %b`), in `promote_address_slots` and `forward_address_slots`.
- A `?:` between two structs that functions return: `value_of_chosen_address` runs before the partial copies become words.
- A lambda past the module's growth budget stayed a call when its object's address came from a pointer slot. A small lambda is
  now always inlined (`slot_arg_call?`).
- `fold_const_tables`: an element of a `const` global at a constant place (`SH_C3[1]`) is its initial value. A `__constant__`
  variable (the host may set it: its global has a section) and one that is not const are still loaded.

The kernel has no frame now and takes 343 ms instead of 422 ms (nvcc 207 ms). What is left is spread over many places: three
times nvcc's branches, and bytes that are sign-extended by two shifts before their conversion to float.

## Loop unswitching (`--unswitch`, GPU device modules)

A loop whose body tests a local scalar that the loop never writes becomes two copies of the loop under one test made before it:
`(block (let %c T (load T $S)) (if %c (then LOOP') (else LOOP'')))`, where each `(if %r ...)` on a register that loads `S` is
its `then` statements in `LOOP'` and its `else` statements in `LOOP''` (as a `block`, so `break` and `continue` keep their
loop; the second copy's registers are renumbered). Conditions: `S` is only loaded and stored by name (its address is not taken,
so no call or pointer writes it), nothing in the loop (nested loops included) stores to it, and the register is not changed by
a `set`. A loop with labels and `goto`s is unswitched when its gotos jump to its own labels and no goto outside jumps into
it (a `switch`'s `break` is such a goto): the second copy's labels get the suffix `.iusN`. A loop with an asm block is left
alone, and so is one over 40000 nodes or past the function's budget (it may at most double). Innermost loops first; the test
made for an inner loop does not unswitch an enclosing one again. A `#pragma unroll` marker before the loop's for-block,
`(eval (call void &"__nfcxx_unroll")) (block (store $I V) (loop ...))`, is moved into both arms, each before a for-block of
its own, so both copies are unrolled. Only with `--device-module`; the CUDA driver passes it after `--sroa`
(`NFCXX_CUDA_UNSWITCH=0` turns it off).

A loop with an operation between threads (a shuffle, a vote, a barrier, or a call that may have one) is unswitched only when
`S` has the same value in every thread of the block (`us_varying`): it is made of
constants, the parameters of a kernel (`--kernel-roots` names the kernels) and the block's ids and sizes, and so is every
test that chooses among its values. Otherwise the threads of one warp would reach the operation in different copies of the
loop, which CUDA leaves undefined for the `.sync` operations, and ptxas makes them wait for each other.
InstantGS's `fusedssimCUDA` tests "this thread's column is in the image" in its row loop: unswitched it took 207 ms of
kernel time, now 111 ms (nvcc 112 ms), and its backward `renderCUDA` went from 356 to 304 ms. llama.cpp's `mmvq.cu`, whose
`use_gate` comes from a kernel parameter, is compiled as before.

Why: llama.cpp's `mul_mat_vec_q` with the fused gate tests `use_gate` between each row's two dot products. The ifs split the
loop into blocks, and ptxas does not move the gate's loads above them, so the loop issues its loads in four batches and waits
for memory four times; nvcc's loop is unswitched (two loops, the gate one a single block of 25 loads and then the 16 dp4a). See
`docs/notes/llamacpp.md`, "Decode against nvcc", for the measurement: with the device checks on, their branches still split
the loop and the gain is small.

The same kernel's last part sums each row's partial sums across the warp in a `#pragma unroll` loop over the rows, which
tests `use_gate` three times and ends in `switch (glu_op)`. Before labels were allowed, that loop was not unswitched: the
warp left in each block (the others return before it) did the four rows' shuffle reductions and stores one row after the
other, about 1850 cycles against nvcc's 540 (clock64 stamps in a microbenchmark). That cost little while the kernel had 43
registers and ten blocks an SM, but with `__launch_bounds__` (96 registers, five blocks) the block's registers stay held
through that tail; unswitched, the rows' reductions interleave as nvcc's do.

## Use

**Path B host builds** (`scripts/pathb-cc`, the nfcxx driver's Path B route) run the inliner by default. `--ir-opt=none` turns the
passes off, `--ir-opt=LIST` names others, and `--ir-opt-max=BYTES` sets the largest IR they run on (default 268435456; larger units go
unoptimized with a message). The inliner is preceded by `--prune-unused`: only what a definition of external linkage reaches
is kept, as a host unit of libstdc++ and vulkan.hpp is mostly unused template instances (`ggml-vulkan.cpp`: 42720 functions and
129 MB of IR, 8248 and 48 MB after; the inliner then takes about 30 s). `--ir-opt=LIST` sets the passes (`--ir-opt=inline` turns the pure-call hoisting off, `--ir-opt=none` all of them); `pathb-cc.rb` no longer reads `NFCXX_IR_OPT`. The environment variable `NFCXX_IR_OPT_MAX` still works. The device
passes below still read `NFCXX_IR_OPT`.

`NFCXX_IR_OPT=inline` makes `scripts/sycl-build.rb` run the pass on the device IR before the SPIR-V emitter (any list of passes
separated by commas). Unset, the IR is unchanged.

Checks: `tests/pathb-ir-opt/run.sh` (the golden output for `tests/gpu/device/helper.ir`); the Vulkan SYCL programs of
`tests/sycl/run.sh` with `NFCXX_IR_OPT=inline` must give the same results as without it. On Radeon 8060S (RADV) all 26 programs of
the Vulkan list do, with 1158 to 1396 calls inlined in each of the nine programs counted (most of them in the library code the programs reach).

## Measured (vecadd, 2^20 floats, local 128, Radeon 8060S)

| | functions | calls | RADV instructions | GPU time per dispatch |
| --- | --- | --- | --- | --- |
| without | 17 | 23 | 779 | 2.06 ms |
| `--inline` | 3 | 2 | 582 | 2.06 ms |

Stores go up (365 against 263): the arguments of an inlined call are stored into its slots, and those scalars are Function
variables, which the driver promotes. The frame stays 96 bytes (the `byval` `nd_item`).

## Promotion

Promotion of scalar slots (`promote_slots` in the PTX emitter) is not an IR pass here: the SPIR-V emitter already keeps every
scalar slot whose address is never taken in a Function variable, and the driver promotes those. Migrating it would not change
the SPIR-V. The PTX emitter keeps its own promotion until the IR version is checked against its output.

## Next

1. Scalar replacement of aggregates: a struct slot (or a `byval` parameter copy) whose uses are constant-offset loads and stores
   becomes one scalar slot per field, so the `nd_item` stays out of the frame.
2. The PTX emitter: switch its device inliner to this pass once the output matches (llama.cpp's kernels need the same perf).

## byval sizes and scalar replacement (2026-11-05)

- The front end writes a `byval` parameter as `(byval TYPE SIZE ALIGN)` (be/nfcxx_ir.c). The goldens of `tests/pathb-ir` keep the
  form without the two numbers (`ir_norm` in `tests/pathb-ir/run.sh`, as for copy). Two cases of `tests/pathb-ir` (`fold_empty_sfinae`,
  `thread_local_init`) differ with the HEAD front end too, so they are the local EDG drift, not this change.
- `--inline` copies a `byval` argument into a slot of the caller (the size and alignment from the parameter), and binds the
  parameter to that slot's address.
- `--sroa` replaces struct slots whose objects are only read and written at constant offsets by one scalar slot per field. A copy
  between slots joins their groups; a pointer slot that holds a struct's address (the inlined callee's `this`) is promoted to that
  address first. A group is refused when a use is not modelled (a call argument, a stored address, nonnull, index), when fields
  overlap with different types, or when a copy out of the group does not cover every byte. A function whose rewrite would lose
  a definition is left as it was (checked by `defined_values_ok?`).
- Measured: the Vulkan suite is identical with `NFCXX_IR_OPT=inline,sroa`. The vecadd frame is still 144 bytes (the entry wrapper's
  `it` and the copies of it): 458 groups are refused for copies out that do not cover every byte, and some pointer chains remain.
- Next: complete the field coverage of a group that is copied out, with filler fields for the bytes no access reads (the bytes come
  from the copy in, so they are defined), which removes most of the refusals.

- Filler fields: a group that is copied out gets scalar fields for the bytes no access reads (the copy in gives them their values).
  A `nonnull` on an object's address is dropped with the object. The Vulkan suite matches the baseline with `inline,sroa`.
- Still open for the vecadd frame: the inlined `sycl::id` constructor zeroes its array with a dynamic index into the `nd_item`
  (`(index %p %i 8)` after `(bounds %i 1)`). A group with a dynamic index is refused, which is correct without more information. The
  next step is array scalar replacement: an index bounded by `(bounds %i N)` with a small N becomes a chain of constant-index accesses.

- `--sroa` first folds an index that a `(bounds I 1)` check has proved to be 0 into the base (`fold_unit_index`). The Vulkan suite
  still matches the baseline.
- What remains for the vecadd frame: the `sycl::id` copy in the entry wrapper indexes its array with a loop counter that the IR
  has no bounds check for (the loop runs over the template's dimension count, 1). Removing it needs loop-bound analysis
  (or unrolling a counted loop with a constant trip count) before the index is known.

## Analysis and unrolling (2026-11-05)

`--sroa` now runs these steps, in this order, on each function:

1. **Counted loops** (`unroll_list!`, `try_unroll`): the front end's `for` loop `(loop (body (let C ...) (if C (then) (else
   (break))) REST...) (step LOAD ADD STORE))`, with `C` = `counter < N` (constants), a counter that starts at a constant (the last
   store to it before the loop), a step of +1, no other store to the counter in the body, and no other break or continue, is
   replaced by its body and step, copied `N - K` times (at most 4) with fresh names per copy.
2. **Constant propagation** (`cprop_function`): a scalar slot whose uses are all plain loads and stores gives its loads the
   constant of the latest store in the same list. An arm or a block keeps what is known on entry; a loop or a switch keeps only
   what it does not store. A let that is a constant (or a `wadd`/`wsub`/`wmul` of two constants) is replaced in its uses; a
   register assigned with `set` is not a constant. An index by a constant is an offset of the base.
3. **Unit indexes** (`fold_unit_index`): after `(bounds I 1)`, `(index B I S)` is `B`.
4. **Scalar replacement** (as before), with copies of addresses as aliases and `nonnull` of a replaced object dropped.

Result on the vecadd benchmark (2^20 floats, RADV):

| | frame | RADV instructions | GPU time per dispatch |
| --- | --- | --- | --- |
| no passes | 96 bytes | 779 | 2.06 to 3.4 ms (noisy) |
| `inline,sroa` (now the default) | 16 bytes | 133 | 0.015 ms |

The GLSL reference, measured in the same session: 0.0126 ms per launch batched, 0.038 ms synchronous; ours is 0.052 ms
synchronous. The Vulkan suite (26 programs, RADV) is identical with the passes on, and `tests/pathb-ir-opt/run.sh` has golden
checks for `--inline` and for `--inline --sroa` on `helper.ir`.

`NFCXX_IR_OPT=off` turns the passes off in the SYCL device build; `--report` prints the refusal reasons, and the refusals of a
function whose rewrite would lose a definition are reported as such.

## Wider use (2026-11-05)

- **AMD `.cu` path** (`NFCXX_CUDA_TARGET=amdgpu`, `amd_build` in `scripts/nfcxx-cuda-device.rb`, the bash `cu_amd_build` before the port): the passes run on the device IR before
  `pathb-amdgpu-emit`, on by default. `NFCXX_IR_OPT=off` turns them off. `tests/cuda/amdgpu/run.sh` passes with them on and off. The
  compile sweep (`tests/cuda/amdgpu/sweep.sh`, 214 files) gives the same 155 ok / 23 refused / 36 fail with and without them, once
  `pathb-amdgpu-emit` accepts the bare-operand values that the passes create (`(let %D T %K)`, fixed in `main.cpp`).
- **Measured:** the `mul2` benchmark (2^26 ints, no structs) is the same with and without the passes, about 2.3 ms per launch and
  about 232 GB/s, which is the memory limit. The passes help code with struct locals and address chains, such as the SYCL kernels.
- **PTX path** (`device_build` in `scripts/nfcxx-cuda-device.rb`, the bash `cu_device_build` before the port): the passes are wired in but opt-in (`NFCXX_IR_OPT=inline,sroa`). `pathb-ptx-emit` also accepts
  the bare-operand values now (`emit_fn.cpp`). The device goldens emit the same kernels with the passes on, but there is no NVIDIA
  GPU and no `ptxas` here, so the PTX output has not run; it stays opt-in until it has.
- **SYCL device build**: the default passes (`inline,sroa`) apply to every backend (Vulkan, OpenCL, Level Zero, WebGPU), since the
  device IR is shared. Only the Vulkan path has run here; the others need the Intel GPU or Chromium.

## NVIDIA RTX 5050 (sm_120), 2026-11-06

The GPU was not visible at first (the driver was not loaded then); `nvidia-smi` and `/usr/local/cuda-13.4` work now. The PTX
path runs here, so the passes were tested on it:

- **Suite:** `tests/cuda/run.sh` gives the same failures with the passes on and off (the golden-file failures of `device unit`
  predate this work). Only the `grid_sync_nobarrier` mutant's mismatch count differs, and it is caught in both runs.
- **Struct kernel** (`Pt` by value through two helpers, 2^24 threads): 4.97 ms per launch off, 2.96 ms on, same checksum.
- **mul2** (2^26 ints): 1.83 ms either way, 292 GB/s, the memory limit.
- The passes are on by default for the PTX device build now (`NFCXX_IR_OPT=off` turns them off).

Bugs found on the way and fixed:
1. `pathb-ptx-emit` refused the `(byval TYPE SIZE ALIGN)` form the front end writes (it wanted two items). A regression of the
   byval change; it accepts both forms now. `.version` is 8.7 for sm_100 and later (ptxas refused 8.0 for sm_120).
2. Constant propagation folded a value from a register that is assigned with `set` (a ternary) before it knew the register was
   assigned, so `(i == 5 ? 1 : tab[i & 7])` became 0 in every lane. Assigned registers are decided before the walk now.
3. Scalar replacement refused a group after it had merged it with another (the copy edges), so a slot passed by address to a call
   was replaced anyway. Refusals are applied after the merges now.
4. The driver's device-IR hook returned a failing status when its variable was unset, which stopped the build silently. Fixed.

## Vulkan unroll cap (2026-11-06)

- The `groups` SYCL test (tests/sycl/groups.cpp) fails on lavapipe (`VK_ICD_FILENAMES=.../lvp_icd.json`) when the 13th counted-loop
  unroll is applied. That unroll is the one-iteration linear-id loop of `__nfcxx_sycl_entry_nd`. Float `reduce_over_group` returns 0 in
  the failing build. RADV and NVIDIA pass the same binary.
- Ruled out: the SSA and e-graph stages (the failure remains with them off), and the C++ and Ruby SPIR-V emitters (both fail). The
  two pass outputs are semantically equivalent, and both modules have the same 19 barriers and validate with `spirv-val`.
- Not a code-size effect: the 13th unroll removes 14 function-storage variables from `groups`, and the vecadd benchmark is unchanged.
- Workaround (`scripts/sycl-build.rb`, Vulkan default): `unroll-cap-in=nfcxx_sycl_entry,unroll-limit=12`. The cap counts only
  unrolls in entry kernels, so other functions keep their unrolls. A global cap was tried first and removed vecadd's unrolls, because
  earlier functions used up the count. `--unroll-min-trip=2` was also tried and removed the vecadd unrolls too.
- Verified on lavapipe: the full `tests/sycl/run.sh` Vulkan section passes (98 ok). The WebGPU section was skipped in that environment.
- Open: the root cause is unknown. Revisit the cap once the lavapipe or emitter cause is found.

## Early returns in loops and switches, wider unrolling (2026-11-09)

- **Early returns** (`expand_call`, `early_returns`): a callee whose returns are not all in tail position becomes
  `(loop (body STMTS... (break)) (step))`, and each return stores its operand to the slot `ret.iK` and breaks. A return inside a
  loop or switch of the callee was refused before ("return in a loop or switch"). Now it also stores true to a slot `done.iK`
  (bool, set to false before the one-trip loop), and after each loop or switch that holds such a return comes
  `(let %T bool (load bool $"done.iK")) (if %T (then (break)))`. Each break leaves one level, so control reaches the end of the
  one-trip loop. The tests go in the statement list that holds the loop or switch, so a `break` or `continue` of the callee keeps
  its C meaning (a `continue` in a switch continues the enclosing loop, a break in a switch leaves the switch).
- Check: `tests/pathb-ir-opt/return_in_loop.ir`, which has a return in a loop, in a nested loop, in a switch in a loop next to a
  `continue`, and in a loop in a switch of a void callee. After `--inline` and after `--inline --sroa`, `main` gives the results of
  the same functions compiled by gcc (`return_in_loop.args`) in both interpreters of `scripts/pathb-ssa.rb --run`. The inlined
  module also passes `tests/pathb-egraph/check.rb cases` (61 equal runs) and gives the same results after
  `pathb-ssa.rb | pathb-ssa-structurize.rb`.
- **Unrolling** (`try_unroll`): the test is any of `lt`/`le`/`gt`/`ge` (signed or unsigned), `eq` or `ne` of the counter and a
  constant, with the counter on either side (`0 < mask`). The counter may be `int`, `unsigned_int`, `long`, `unsigned_long` (and
  the `long_long` types). Its step may be `wadd`, `wsub`, `wmul`, `cshl` or `cshr` by a constant, as a let and a store or as one
  store of the expression. The trips are found by running the counter from its start value until the test fails (at most
  `UNROLL_MAX`, 4). A value that leaves the type's range, or a shift count outside `[0, width)`, refuses the loop. A loop of no
  trips becomes its test prefix, which the later passes drop. The test prefix also runs once after the last trip when it holds
  anything other than lets without a call. Two new checks make the unroller safer. The step's operation must use the value the
  step loaded. The counter slot must not be used other than as a load or store address (`unroll_escaped_slots`), so a store
  through a pointer cannot change it.
- On the mmvq kernels, the unroller refused these shapes before: `elem < 2` / `< 4` / `< 32` with `elem += 16` (unsigned long),
  the sub-group butterfly `for (mask = 8; 0 < mask; mask >>= 1)` (4 trips), `i < 1` on unsigned long, and `i = 1; i < 1` (no
  trips). All of them are unrolled now in the q4_0, q8_0 and q6_K `mul_mat_vec_q` kernels. What remains is the runtime
  `i < blocks_per_row` loop (`i += 8`) and the do-while loops of the half-to-float conversion (`man` normalisation, a data-
  dependent trip count).
- Check: `tests/pathb-ir-opt/unroll.ir`, where `main` matches gcc (`unroll.args`), five loop shapes are unrolled, and the loop whose
  counter is written through a pointer stays.

## Compile time (2026-11-09)

On the mmvq.cpp device IR (`raw.o.dev.ir`, 25 MB, 7366 functions) the passes took most of a 30-minute build, and with the early
returns inlined (above), the inline output grows from 226 MB to 672 MB. These changes keep the output text the same. That was
checked byte for byte on the inline output of the whole module, on `--sroa` of the q4_0, q8_0 and q6_K kernels, on the two
largest functions, on a 184-function sample of the inlined module, and with the tests.

- Inline (`inline_pass`): each function's largest id is kept per form (by identity) and computed again only for a rewritten
  function. A function with no call statement of a module function is not walked again. `max_id` reads the digits in place, and
  `refusal` reads its atoms and heads in one walk.
- Scalar replacement rounds (`sroa_pass`): the round's input is kept as a copy and compared form by form (`same_text?`). Before,
  two `show` texts of the whole function were built per round. A round whose result is its input ends the rounds, the first
  round too, because the next round would read the same text and give it again.
- `promote_address_slots`: the statements after each pointer store were walked again for each store, which is quadratic in a
  long list. Now one index per list (`suffix_index`) gives the uses after a position. The walk also skips forms with no pointer
  store inside.
- `fold_unit_index` memoizes the sets of each form (it walked every subtree once per enclosing level). `cprop_function`,
  `defined_values_ok?` and `unroll_escaped_slots` count in one walk without building the atom and form arrays.
- Output: `show_to` appends to one buffer per top-level form.
- Workers: the functions of `--sroa` are independent, so they are shared out by size among forked workers (`--jobs=N`,
  `NFCXX_IR_OPT_JOBS`, default: the processor count up to 8). Each worker sends back its functions' text. With
  `--unroll-limit` (a count across functions) the pass stays serial. A worker takes the next function as it is free (heaviest
  first), and with `--unswitch` it unswitches the function too. Its function comes back as text, which `main` writes as it is:
  loading the unrolled forms back (Marshal) took the parent longer than the output.
- Inliner (`inline_pass`), on mmvq.cu's device unit (993 functions, 0.97M nodes in, 3M at the end, 455 kernels): 63 s to
  about 17 s, the same output. Each round walked every function again: the callees' costs and refusals (`node_cost` of the
  same callee for each call), the reference counts of the whole module (`find_called_once`), whether a caller calls a module
  function at all, its largest id and its node count. Now the facts of a function form are kept while the form is the same
  object (`fn_facts`, `module_ref_counts`), a caller's node count grows by what its copies add (`st[:grown]`) instead of a
  walk, `rewrite` returns a list in which nothing was expanded as it is (the unchanged parts are shared, not copied, which also
  halved the peak), and a caller whose last visit inlined nothing is not visited again while nothing it read has changed
  (`inline_noop?`; its copy counter advance and refusal counts are replayed). The inlining itself stays serial, since a caller
  reads its callees as the callers before it in the round left them, and the copy numbers `.iK` run through the module; under
  `scripts/pathb-ir-opt-par.rb` the walks of each round's changed functions (`inline_form_facts`) and `prune_pass`'s names of
  each function (`prune_node_names`) run on forked workers, with the garbage collector off there (a collection would mark,
  and so copy, the whole heap the worker shares with the parent). `PATHB_IR_OPT_FORK_MIN=0` forks them for a small module.
- Unreachable functions (`prune_pass`) are dropped before `--inline`, and again after it, from a SYCL device module.
  Such a module is one with functions named `__nfcxx_sycl_entry_`, which are the roots of all three emitters. The pass is
  on by default with `--inline` or `--sroa`. `--no-prune` keeps every function, and `--prune-unreachable=SUBSTR` names other
  roots. A function's `&"name"` atoms count as references, called or not. A global or data object is kept only when a reached
  function or object names it (`@"name"`, `$"name"`, `&"name"`): an object no reached code names is dead, and the functions only
  it names are dropped with it. (Before, every global and data form was a root: on `ggml-sycl.cpp` that kept 5354 of 9756
  functions, 23.6 MB of text, and `--inline` grew it to over 12 GB; now 290 functions and objects of 15308 are kept, and
  `--strip-eh --inline` takes 12 s with a 0.47 GB peak, the whole `--strip-eh --inline --sroa` 22 s with 0.54 GB.)
  The emitters only take what the entries reach, so the kernels are the same code. Their slot names (`.iK`)
  differ, because fewer calls are counted. On mmvq, 1693 of the 7366 functions are reachable before inlining and 564 after
  it. The inline output is 57 MB instead of 672 MB, and every later stage (SSA, e-graph, structurizer, emitter) reads it.
  Modules without SYCL entries (the tests, the CUDA paths) are unchanged.
- `SROA_ROUNDS` is 8 (was 4). An unrolled loop's copies are only walked in the next round, so a nest of loops unrolls one level per
  round. With more loops unrollable, 4 rounds left some mmvq entry kernels half unrolled: one had 282 loops and 44 aggregate
  slots, against 39 loops and none before. The rounds still end as soon as one changes nothing. Unrolling the copies in the same
  walk was tried too. It needed fewer rounds but left more aggregates (an int store and byte loads of one `sycl::vec<int,1>`
  that a later round would have split apart). On a 44-function sample of the pruned inlined module, against the old unroller:
  aggregate slots 339 against 346 (2208 against 2232 bytes), loops 366 against 491, text +12%, and only one function is
  worse (2 more loops). Time: 20.5 s with 8 workers against 182 s serial before.
- Measured on `exp/raw.o.dev.ir` with `--strip-eh --inline --sroa`. Before: the coordinator's run was killed after 139 minutes,
  and an inline-only run took 14:55. Now: 8:04 wall (2444 s of CPU across the workers) with a peak RSS of 1.6 GB per process.
  The output is 192 MB. Inline alone over every function (`--no-prune`) takes 7:10, against 13:19 before, and gives the same
  text.

## Structs of device kernels in registers (2026-12-25)

InstantGS's `renderCUDA` kept its small structs in the stack frame (570 local-memory accesses, nvcc 20) and trained 25 times
slower than with nvcc's kernels. These steps run for device modules only (`--device-module`; splitting fields needs
`$sroa_split` too), so host output is the same as before:

- **`__forceinline__`** was an empty macro. It is `__attribute__((always_inline))` now, `cuda-rewrite` adds the `inline` that the
  attribute needs (`inline_forceinline`), and the front end writes `(always-inline)` on the function. A lambda's call operator
  is inlined up to 4 times `--max-callee`.
- **memcpy** of a constant size is a `copy` before inlining (`memcpy_to_copy`). Its alignment is that of what the arguments point
  to before their conversion to `void *`, also through the argument's temporary (`pointer_sources`).
- **Fields that overlap with different types** (a float read as its bits, a union) are split into unsigned pieces
  (`split_fields`, `split_load`, `split_store`). A field that a copy of a part cuts is cut at the part's edges into the widest
  aligned pieces. It was cut into bytes, and InstantGS's blend loop put each color together from 4 of them: 68 instructions a
  step, now 26, as nvcc.
- **Addresses**: a pointer slot that holds one object's address (`forward_address_slots`), an address chosen by an `if`
  (`value_of_chosen_address`), an inline asm's output (`asm_outputs_to_scalars`), a copy of part of an object
  (`partial_copies_to_words`). A register whose value changes after the choice is left alone.
- **An index known only at run time**, when it is only read and the array has at most 4 elements, is a chain of selects
  (`select_small_indexes`).
- **Loops** whose counter is compared after a conversion (`k < sizeof t / sizeof t[0]`) unroll.
- **The emitter** (`tools/pathb-ptx-emit`) reads a by-value kernel parameter in place when it is indexed or copied from, too, and
  keeps a slot in a register that an inline asm writes or that is read as another type of the same size.

These still have a frame: a store at a run-time index, a union written a member at a time, a chosen pointer kept in a variable
that is read several times, a loop with a one-byte counter. `tests/cuda/structs` checks their results.

llama.cpp's units before and after (instructions in all kernels; bytes of stack in all kernels): mmvq 1,703,904 to 1,695,376 and
17,088 to 9,328; fattn-tile dkq64 37,992 to 38,880 and 3,496 to 2,632; fattn-vec f16-f16 28,536 both and 1,696 to 1,072; mmq
q4_0, binbcast, norm, rope and conv2d the same. dkq64 compiles in 76 s instead of 61 s; mmq q4_0's time differs
more between two runs (92 to 149 s) than between the two compilers.
