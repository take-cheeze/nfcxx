# miura1729's mruby optimizations, and what mrbbc can take from them

Hideki Miura (miura1729) has spent more than ten years making mruby fast in two quite different ways:

- **mruby JIT** (<https://github.com/miura1729/mruby>, branch `master`): a tracing JIT inside the mruby VM. It records
  the types it sees while the interpreter runs, emits x86 code with Xbyak, and exits back to the interpreter when a guard
  fails. Its notes are on Qiita (links below).
- **mruby-meta-circular, "MMC"** (<https://github.com/miura1729/mruby-meta-circular>): an ahead-of-time compiler written
  in mruby. It builds SSA from RITE bytecode, runs a whole-program type inference, and writes C.

mrbbc (`tools/mrbbc`, see [mrbbc-pathb.md](mrbbc-pathb.md)) is closer to MMC in shape: it is ahead of time and reads RITE.
In its rules it is closer to the JIT: it supports all of mruby and gives the same answers as mruby, overflow and
redefinition included. A JIT idea transfers when the fact it relies on can be proved statically. An MMC idea transfers
when it does not depend on MMC's closed-world, no-overflow assumptions, or when mrbbc can keep a guarded fallback.

This note lists the ideas by source and marks each one:

- **done**: in mrbbc now; the section of `mrbbc-pathb.md` that describes it is named.
- **next**: transferable; planned below.
- **later**: transferable, but needs an analysis mrbbc does not yet have.
- **no**: depends on runtime feedback or on an assumption mrbbc does not make.

## Sources

| Source | Content |
| --- | --- |
| "mrubyのJITの概要" (<https://qiita.com/miura1729/items/a1828849ec8fec596e74>, 2017) | overview of the JIT: trace recording, `reginfo`, guards, side exits |
| "mrubyのJITの最適化事典" (<https://qiita.com/miura1729/items/391e6d86dec94f4322cc>, 2014) | the catalog of the JIT's optimizations, thirteen entries |
| "mrubyの可変引数最適化" (<https://qiita.com/miura1729/items/f6bab26eecfa1ebc78a8>, 2015) | `*args` with one element kept without an Array; rewriting `OP_ENTER` |
| "mrubyのJITにおけるメソッド再定義の対処方法" (<https://qiita.com/miura1729/items/1ab49d34acf3e9e447f8>, 2015) | redefinition: patching the compiled entry and the callers |
| "mruby-inlineドキュメント" (<https://qiita.com/miura1729/items/31995c886f8c9f5b3ffc>, 2016) | inline C in Ruby source, by patching instructions |
| `include/mruby/jitcode.h`, `src/jit.c` in miura1729/mruby | the code generator: `gen_type_guard`, `ent_jmpif_inline`, `OVERFLOW_CHECK_GEN` and others |
| mruby-meta-circular `mrblib/` (`typeinf.rb`, `type*.rb`, `cgen_c*.rb`, `saa.rb`) and its write-ups (Qiita 86018639e649089fa7dc, d04e86e708dd00cf3814, 9b932933c673a0b4f34e) | MMC's type inference, escape analysis and C generation |
| "あなとみー おぶ mrubyのJIT", parts 1 to 13, on the author's Hatena Diary (`miura1729.hatenadiary.org`, formerly `d.hatena.ne.jp/miura1729`, 2013–2014) | how the JIT is built: dispatch hooks, the VM-state struct, code variants, inline call and return, guards, primitives, `new`, type inference |
| Qiita: "PArray" (daf853b4b5d45f4166c6), the 64-bit port (11d6d7f85ea9ce7230fe), tail calls (0d1be13512821be2e410), the JIT2 plan (770349b167e62fce9d7b); the blog entry on mruby-mmm (2014-05-25) | SIMD vectors, x64 register pinning, object reuse |

## The JIT's catalog

| Optimization | What the JIT does | mrbbc |
| --- | --- | --- |
| `MOVE` removal | the destination becomes an alias of the source in `reginfo` | no: the registers are memory slots the GC scans; QBE already forwards the store to the next load |
| boolean unboxing | `LT` then `JMPIF`/`JMPNOT` branch on the CPU flags | **done** (Register facts: fused comparisons) |
| `LOADI` without a type tag | skip writing the tag when the register already held an integer | not needed: the tag is in the word in layouts 4 and 8 |
| `CALL` merged into `SEND` | `b.call` compiled like any other send | **done**: `b.call` on a block parameter is a yield (Blocks) |
| `LAMBDA` optimization | Proc objects pooled and reused when they do not escape | **later**: needs escape analysis (see MMC) |
| method inlining | inline the callee's trace | no for now: the author names it the source of most of his bugs; mrbbc would need a guard on the receiver's class and the method epoch, plus a deopt path |
| accessor inlining | three-instruction `GETIV`/`SETIV` methods become a load or a store | **done** (Register facts: Accessors at their call sites) |
| arithmetic overflow | compile as if none, invalidate the code on the first overflow | **done** another way: tagged `+`/`-` with an overflow test, `jno` style |
| callinfo alignment | pad `mrb_callinfo` | no: mrbbc has its own frame layout |
| guard removal | drop a type guard for a register whose type is already known | **done** for integer constants (KnownInts); **later** for a type that a guard proved earlier in the block |
| literal folding | `LOADI R2, c; ADD R1` uses the immediate | **done** (KnownInts) |
| primitive-izing frequent methods | `Integer#/`, `Array#[]` and similar compiled inline (the blog's part 11) | **done** for integer `/` and `%`, for Float in the runtime (below), and for `Array#[]`, `Array#[]=` and `size` in the lowered code (mrbbc-pathb.md, "Array indexing inline") |
| instance creation | `new` plus `initialize` without the generic path | partly: `emit_new` calls `initialize` directly when the class is known |

## The other JIT articles

| Idea | mrbbc |
| --- | --- |
| varargs: a `*args` that holds one element is kept in a register, and `OP_ENTER` is rewritten | **later**: needs proof that the rest Array does not escape |
| redefinition: patch the compiled entry and every caller when a method is redefined | **done** another way: a global method epoch invalidates the inline caches (Optcarrot's route: Lookup speed) |
| mruby-inline: C code inside Ruby source | no: mrbbc's native methods are written in the runtime (`mruby_compat`, Native mrbgem methods) |

## The blog series

"あなとみー おぶ mrubyのJIT" explains how the JIT works inside. Most of it is about how a trace is recorded and how it
exits; the optimizations are listed below.

| Idea | What the JIT does | mrbbc |
| --- | --- | --- |
| code variants keyed by the predecessor pc and, for methods of fewer than 5 instructions, the caller pc (parts 2, 5, 7) | the same bytecode gets different machine code for each path into it; tiny methods get a copy per caller, which is how accessors were first inlined | no as such (needs the trace); its static parts are KnownInts and the accessor inlining |
| inline call and return (part 8) | `ENTER` to `RETURN` of a callee compiled inside the caller's trace, with no VM round trip; about 2× mruby overall | no: mrbbc calls a compiled function already; it has no interpreter round trip to remove |
| guards recorded once (parts 9, 13) | a guard records the type it proved in `reginfo`, so a later guard on the same register is skipped; `reginfo` is copied from the predecessor, so no merges are needed | **done** for constants and for types proved by constants and arithmetic, merged at joins (plan item 2); a passed guard is not a fact, as its slow path joins right after it |
| primitives (part 11) | `mrbjit_define_primitive(class, name, generator)` registers a code generator for a C method; the send site runs it instead of calling the method. The author calls this the main source of the 2–4× | **done** for the operators the runtime treats as builtins (`builtin_op`), and for `Array#[]`, `Array#[]=` and `size` behind a class check ("Array indexing inline" in mrbbc-pathb.md); Float is inline in the lowered code (Floats in the lowered code, Type facts) |
| `new` without `funcall` (part 12) | allocation plus a direct call of `initialize`; `RETURN Ra` in `initialize` rewritten to `RETURN R0` | **done** (`emit_new`); the return value is ignored, so no rewriting is needed |
| mruby-mmm (blog, 2014-05-25) | `obj.move` hands an object back to its class's cache, and the next `new` reuses it; ao-bench 18% faster | **later**: the same thing done automatically is escape analysis |
| PArray (Qiita) | `PVector4`: a vector of unboxed doubles, `+` and `-` with SSE; 4.7× the Array version on the JIT | no as a class; the unboxed doubles are plan item 1 |
| x64 port (Qiita) | 32-bit offsets from a pinned `mrb`; fixed registers for regs, `mrb`, `mrb->c`; slower than x86 because of the fixed roles | no: QBE and the C compiler allocate registers |
| tail calls (Qiita) | mruby's `TAILCALL` exists but is off: it breaks `local_variables` and gains little | no |

The author's later plan ("JIT2", and the MMC write-ups) points the same way as mrbbc's plan below:
- an SSA IR with type inference;
- types widened to "any" as soon as the analysis gets expensive, the lesson MMC taught.

## MMC

MMC is a whole-program compiler. It assumes the program is closed (no `eval`, no later redefinition) and that integers do
not overflow. Its main ideas:

| Idea | How MMC does it | mrbbc |
| --- | --- | --- |
| SSA from RITE | `saa.rb`, `irep.rb` | mrbbc lowers instruction by instruction to Path B IR; QBE or the C compiler builds SSA from the memory slots it can prove local |
| polyvariant specialization | each method is inferred and generated once for each tuple of argument types ("tup") | **done** for the numeric kinds the type facts prove at a call site (see "Methods specialized by argument types" in `mrbbc-pathb.md`): the lookup's branch of the method calls an entry lowered with its parameters' facts, so the open world keeps the generic entry for every other path |
| branch refinement | `nil?`, `is_a?` and `i < ary.size` narrow a variable's type on each branch | partly: small loops of arithmetic are versioned on their operands' types, with one guard per loop entry (`ver_loops`) |
| unboxed numbers | `mrb_int` and `mrb_float2` locals in the C code | **next** for Float temporaries (below) |
| escape analysis ("place" sets) | objects, Arrays and Procs that do not escape are `alloca`ed; objects returned one or two levels up are bump-allocated in the caller's area | **later**: the largest win on allocation-bound programs (vec, nn below), and the base for the `LAMBDA` and varargs ideas |
| instance variables as C structs | a class's ivars become a fixed struct | no: mrbbc keeps mruby's open ivar tables; the accessor inline cache covers much of the cost |
| static dispatch | a call site with one possible class is a direct call; two classes give a two-way branch | partly: mrbbc's inline caches check the class and the epoch first; a direct call needs the closed world |
| blocks as direct calls | a non-escaping block is a C function with a stack env struct; captured locals are copied in and out | **later**: needs escape analysis |
| liveness-pruned GC roots (gctab) | only the live slots are roots at each call | **later**: mrbbc scans every register slot of every frame |
| thread support | pthread mutexes around shared objects | no: not in mrbbc's scope |

The pitfalls MMC's own record shows, which mrbbc should avoid:

- Literals, symbols and escape facts were part of a type's identity, so the number of specializations exploded.
- There are no overflow checks, so results differ from mruby past `mrb_int`.
- The fixpoint iteration is capped at five rounds, so the inference is not sound in general.
- optcarrot never finishes compiling.

mrbbc's rule is the opposite: every fact must hold on every path, and anything unproved takes the general path.

## Where the time goes now

Valgrind instruction counts, layout 8, QBE backend, before the work below. The programs are scratch benchmarks: a
Mandelbrot loop, a prime sieve using `%`, a 2D vector class with `attr_reader`s, and a small neural network step.

| Program | Instructions | Main costs |
| --- | --- | --- |
| mandel | 2.22 G | `mrbbc_binop` about 35%; then malloc, free and `gc_alloc` for boxed Floats (every Float `LOADL` and every Float result allocates) |
| primes | 480 M | `intern_lookup` and `find_def_sym`: `Integer#%` went through the full lookup, since `builtin_op` did not count it as Integer's own |
| vec | 305 M | malloc for objects and Floats, `ivar_node`, `check_mutable` |
| nn | 232 M | `mrbbc_binop` and Float allocation |

Floats are the common cost: the word layouts box every Float.

## Done in this round: integer `/` and `%`, and Integer's own operators

The catalog's "primitive-izing frequent methods", for integer division:

- `/` and `%` with two small integers run inline (`emit_binop_fast` in `mrb_lower.cpp`). The code untags both, divides with
  the checked `cdiv` and `crem`, and moves the quotient and remainder toward minus infinity when the remainder's sign
  differs from the divisor's, as Ruby does. A divisor of 0 (ZeroDivisionError) or -1 (the quotient may not fit) takes the
  runtime path. The 16-byte layout still calls the runtime for every division.
- The C emitter (`scripts/pathb-c-emit.rb`) learns `cdiv` and `crem`.
- `builtin_op` in the runtime now counts `%`, `&`, `|`, `^` and `>>` among Integer's own methods, as it already did for
  `+`, `-`, `*`, `/` and the comparisons. This is a speed fix and a correctness fix:
  - Before, these operators always went through the method lookup.
  - A top-level `def %` (a method of Object) shadowed `Integer#%`. In mruby it does not.

primes went from 480 M to 203 M instructions. `tests/mrbbc/lower/int_divmod_fast.rb` checks the edges of both small
ranges against mruby (signs, -1, the most negative small integer, a Float divisor). `int_op_shadow.rb` checks the
shadowing case.

## Done in this round: Floats in the runtime

The first part of plan item 1, without unboxing in the lowered code (see "Floats" in `mrbbc-pathb.md`):

- an early Float path in `mrbbc_binop`;
- small blocks from a free list instead of `malloc` (now the runtime's object pool);
- one box per Float literal site.

| Program | Before | After |
| --- | --- | --- |
| mandel | 2.19 G | 0.75 G |
| nn | 230 M | 97 M |
| vec | 303 M | 228 M |

In mandel, what is left is allocation and collection (about half) and the call into the runtime for each operation.

## Done in this round: Floats in the lowered code

See "Floats in the lowered code" in `mrbbc-pathb.md`:

- The lowered code tests a Float by its header's kind byte and does `+ - * /` and the orderings on the doubles.
- A temporary that only the next Float operator reads stays a double, and is boxed only when something else needs it.
- The C emitter learned `double`, `fadd`, `fsub`, `fmul`, `fdiv`, `lt.f`, `le.f` and `i2f`.

Mandelbrot went from 751 M to 261 M instructions: 2.19 G at the start, 88% fewer in all.

## Done in this round: type facts and Float locals

See "Type facts" and "Float locals across a loop's back edge" in `mrbbc-pathb.md`:

- A forward dataflow over each function's bytecode (to a fixpoint, merging at joins) proves registers small integers,
  Integers or Floats; the operators leave out the tag tests and the runtime paths the facts decide. The sources are
  constants, `MOVE`s and the results of `+ - * /` on proved numbers; a guard that passed is not one, since the runtime's
  path joins the fast path right after it.
- A Float local that no block sees keeps its double and a flag across the loop's back edge, and is boxed only when
  something other than a Float operator or a `MOVE` reads it. A liveness analysis of the temporaries replaces the
  straight-line check of the unboxed temporaries.

| Program | Before | Type facts | And Float locals |
| --- | --- | --- | --- |
| mandel | 270.6 M | 260.5 M | 135.0 M |
| nn | 96.1 M | 93.5 M | 92.2 M |
| vec | 190.6 M | 190.6 M | 188.3 M |

## Plan

In order of the expected gain on the programs above:

1. **Float fast paths and unboxed Float temporaries** (the JIT's unboxed doubles, MMC's `mrb_float2`): **done** (see
   "Done in this round: Floats in the lowered code" above), and a Float local kept unboxed across a loop's back edge:
   **done** (see "Done in this round: type facts and Float locals"). Not done: Float locals in a function with a catch
   table (its protected regions are functions of their own) or that a block reads, and Floats in Array elements and
   instance variables (nn, vec).
2. **Type facts beyond constants**: **done** for "this register holds a small integer, an Integer or a Float" from
   constants and arithmetic results, merged at joins (the catalog's guard removal). A loop versioned on its operands'
   types: **done** for small innermost loops of arithmetic (see "Loops versioned on their operands' types" in
   `mrbbc-pathb.md`): one guard at the loop's entry (small integers, or Floats where the values meet Floats) enters a
   fast copy whose `+ - *` leave for a slow copy on overflow, so the counters and sums stay proved there (mandel 137.5 M
   to 109.4 M instructions, a `sum_to(n, step)` loop 210 M to 144 M). Runs of arithmetic outside such a loop, and branch
   refinement on `is_a?`, `kind_of?`, `instance_of?` and `===` (a case's `when Integer` or `when Float`): **done** with the
   same copies (see "Runs of arithmetic versioned on their operands' types" in `mrbbc-pathb.md`): one guard before the
   run tests the value's own tag, so no lookup of the test's method is needed; a type test only gives the guess. A second
   guess per loop (Float operands where the first guessed small integers with no evidence): **done** there too
   (`sum_to(n, 0.5)` with unknown arguments: 324 M to 220 M instructions). Not done: `nil?`, `== nil` and truthiness
   (no fact of `nil` or of a class would take out work yet), loops and runs that read Array items, instance variables or
   call results (their copies would meet the plans keyed by pc), outer loops and loops with sends or blocks; and, with
   Complex in the build, `Float op x` of an unproved `x` (it may be a Complex).
3. **Escape analysis**, then stack or region allocation of objects that do not leave the frame (MMC), pooled
   non-escaping `LAMBDA`s, and one-element `*args` without an Array (the JIT). **Done** for literal arrays (see "Arrays
   that do not escape" in `mrbbc-pathb.md`): one allocation with inline items; no array at all for a literal whose only
   use is a blockless builtin (`min`, `max`, `sum`, `first`, `last`, `size`, `length`, `empty?`) or an index; and a
   method that always returns a literal of n values hands them to a caller that destructures them without an array.
   **Done** too for literal arrays passed by a self call to a method that only indexes the parameter (`dist([i, 1],
   [2, i])`; "Array arguments read by index" there): the caller asks for them as values and the method copies the items
   to a slot of its frame. `*args`: **done** for a rest parameter that the body only indexes, sizes or forwards in a
   splat call (see "Rest parameters that do not escape" in `mrbbc-pathb.md`): up to eight elements stay in frame
   registers, with no Array, and a forwarding call passes them on directly. Instances of program classes: **done** as
   reuse rather than stack allocation (see "Objects that do not escape" in `mrbbc-pathb.md`). A `new` whose
   `initialize` only sets instance variables from its parameters skips the call. An instance that a method made or a
   producer handed back is put in its class's pool where it dies, and the next such `new` reuses it. Run-time checks of
   the method number and an escape epoch keep the open world. On vec this gives 179.8 M to 116.2 M instructions, with 5
   objects allocated instead of 40003.
   Blocks: **done** for blocks that only a builtin iterator yields (see "Blocks that do not escape" in `mrbbc-pathb.md`):
   a literal block of `each`, `map`, `times`, `upto` or `downto` runs in a loop in its maker with a direct call of the
   block's function, with no closure, and the maker's frame stays on the stack when every closure it makes is such a block
   (the blocks benchmark: 466 M to 198 M instructions). **Done** too for blocks made by blocks (nested loops, at any
   depth, with the creator's frames and disp handed to the direct call) and for `each_with_index`, `select`, `reject`,
   `inject`, `sum`, `count`, `any?`, `all?`, `each_with_object`, `step`, Hash#each, `each_key`, `each_value` and
   Range#each (see "Nested blocks and more builtin iterators" in `mrbbc-pathb.md`; a micro-benchmark of these: 960 M to
   468 M instructions). Literal blocks given to a program method that only yields them, calls them through `&b`, or
   passes `&b` on to a builtin iterator: **done** (see "Blocks given to program methods" in `mrbbc-pathb.md`): the
   closure is a record in the caller's C frame, and the method's second entry calls the block's function directly (a
   custom `each` and `my_times` micro-benchmark: 341 M to 192 M instructions, no closures); the caller's frame stays on
   the heap, since in the open world a later definition may keep the block. Literal arrays passed by a call with a
   receiver (`obj.dist([i, 1], [2, i])`, `Geo.dist(...)`) and a parameter that a method passes on whole to another
   method that only indexes it: **done** (see "Array arguments passed on and calls with a receiver" in
   `mrbbc-pathb.md`; 191 M to 155 M instructions on its micro-benchmark). Pooled lambdas: **done** as reuse per site
   (see "Lambdas reused in a loop" there): a `LAMBDA` whose Proc only `call`, `arity`, `lambda?` and `parameters` read
   is remade in place when the site runs again (81 M to 69 M instructions on its micro-benchmark). Floats that would
   escape into a box: **done** for those that cross calls and indexes, a method's Float return read by an operator, and
   Float instance variables set from an operator's result (see "Floats across calls" in `mrbbc-pathb.md`): vec allocates
   1 Float instead of 220,001, nn 60,004 instead of 260,004; **done** too for a method whose branches join at its
   return, one that returns another such method's value, and a return after a rescue (see "Wider Float returns, and
   rest parameters walked by a block builtin" there). Floats and Integers passed to a program method: **done** as facts,
   not as unboxed doubles (see "Methods specialized by argument types" in `mrbbc-pathb.md`): a call site whose arguments
   are proved numbers calls an entry of the method lowered with those facts (Mandelbrot 137.5 M to 110.1 M
   instructions). Floats passed to such an entry unboxed: **done** (see "Float arguments passed unboxed, and cheaper
   specialized calls" in `mrbbc-pathb.md`): the caller passes the double in a slot of its frame and makes no box, and
   the entry keeps the parameter as an unboxed local (the micro-benchmark makes 7,198 Floats instead of 50,000; with
   facts read by the unboxed operators and the send cache's inline hit fixed, Mandelbrot 106.1 M to 58.0 M
   instructions). `*args` that a block builtin such as `each`, `map`, `inject` or
   `sum` walks as an inlined loop, and a blockless `sum` of it: **done** there too (the loop reads the frame's
   registers; the Array is made only for each's value when it is read). The frame of a method or the main program with
   a `map`, `select` or `reject` site on the stack, and the loops of Hash and Range receivers (`map`, `select`,
   `reject`, `sum`, `inject`, `each_with_index`, `each_with_object`, `any?`, `all?`, and Range#count): **done** (see
   "Map frames on the stack, Hash and Range loops" in `mrbbc-pathb.md`; a Hash and Range micro-benchmark: 424 M to
   236 M instructions, no closures or heap frames). Stack allocation of objects: **done** for an instance a method
   makes and passes only to accessors and to bodies that only read it (see "Objects kept on the stack" in
   `mrbbc-pathb.md`): it is made in a slot of the C frame and moves to the heap before any call the lookup resolves to
   another method, and before any store or return, so its caches hit (a Vec2 micro-benchmark: 1,328 M to 999 M
   instructions). An instance a callee makes as its last act and returns (`def add(o) = V.new(...)`): **done** (see
   "Objects a callee makes in its caller's slot" in `mrbbc-pathb.md`): the caller asks the callee to make it in the
   caller's slot (vec: 95.4 M to 87.7 M instructions, 3 objects allocated, none reused; a micro-benchmark of such callees:
   1,557 M to 1,269 M). A sealed body that passes its parameters on to other sealed bodies, any levels down: **done** (see
   "Sealed bodies that pass their parameters on" there; 923 M to 813 M on its micro-benchmark). Float items of an Array: **done** for the stores of an operator's result into a literal Array that
   the runtime has not read (see "Float items of Arrays" in `mrbbc-pathb.md`): nn allocates 7 Floats instead of
   60,004 (38.3 M to 33.4 M instructions). Float block results of the inline `sum`, `inject` and `map` loops, map's
   results and `Array.new(n, 0.0)` with unboxed Float items, Float readers `def x = @x`, and the identity of copied Float
   locals: **done** (see "Float block results and Float readers" in `mrbbc-pathb.md`; `sum { |x| x * 1.5 }` over 100
   Floats: 402,100 to 4,100 Floats, 113.7 M to 50.6 M instructions). Float locals and a Float return in a function with one rescue, Float upvars that blocks set (a private box written in place), and the blockless `sum` of Floats: **done** (see "Floats across rescues and in blocks' upvars" in `mrbbc-pathb.md`; a Float loop with a rescue: 404,001 to 2,001 Floats, 41.4 M to 21.3 M instructions; `s += x * k` in each: 400,101 to 4,101 Floats). An operator method of objects (`a + b`), a callee that uses its new before returning it, an instance returned two or
   more levels up, and stack objects in blocks and in the main program: **done** (see "Operators, return slots past the
   last act, blocks and the main program" in `mrbbc-pathb.md`; a Vec2 operator micro-benchmark: 2,335 M to 1,215 M
   instructions, 2 heap objects instead of 1,200,002). Not done: scalar replacement of objects, stack objects in blocks
   with a nested block, in bodies with a catch table and in a main program that makes a closure, the 4-byte value of a
   64-bit target, `BLOCK` values reused, a Float returned by a block to a loop other than sum, inject and map, Float
   locals of a function with an ensure or several rescues. `*args` passed whole to a method that only indexes it, the
   frame of a block with a `map`, `select` or `reject` site and a frame with a catch table on the stack, and a native
   mark callback that reads an Array with unboxed Float items: **done** (see "Rest parameters passed to a method that
   indexes them, map frames of blocks and of protected bodies" in `mrbbc-pathb.md`; 1,216 M to 861 M instructions and
   900,000 Arrays to none on its micro-benchmark, and 1,355 M to 1,127 M, 500,000 heap frames and 100,000 closures to
   none on the map-in-a-block one).
4. **Liveness-pruned GC roots** (MMC's gctab): at a call, the GC scans only the live register slots. **Done** in another
   form (see "Live roots" in `mrbbc-pathb.md`): a register liveness pass over the bytecode CFG, and nil stores into the
   dead registers on the edges that enter or leave a loop and where a local dies, so the marker and the frame record stay
   as they are. Functions with a catch table are left alone; the frame's slots (argument vectors) are not pruned.

Item 3 (escape analysis) can build on the two whole-function passes that exist now: the type facts of item 2
(`type_facts`) and the register liveness of item 4 (`live_clears`, `reg_use` in `mrb_lower.cpp`).

## What is left

The "Not done" parts of the plan above, gathered in one list, with what each would take. The instruction counts in the
plan are the measure to compare against.

### Types and narrowing

- **`nil?`, `== nil` and truthiness**: a fact that a register is not nil, or not false, after such a test. No fact of
  `nil` or of a class takes out work yet, so this waits on a consumer: a send whose receiver is proved not nil could
  skip the nil check of the inline cache, or a guard after `x.nil?` could be dropped.
- **Loops and runs that read Array items, instance variables or call results**: their copies would meet the plans keyed
  by pc (the escape, Float-item and return-slot plans), so the versioned copies need those plans copied with them, or
  keyed by copy.
- **Outer loops, and loops with sends or blocks**: only small innermost loops of arithmetic are versioned now.
- **`Float op x` of an unproved `x` with Complex in the build**: `x` may be a Complex, so the operator stays a send.

### Floats

- **The inner loops of nn and vec**: they read Floats from Array items and instance variables, which have no type fact
  yet (the item above), so their arithmetic still checks tags on every operation even when nothing is boxed.
- **Float locals of a function with an ensure or with several rescues**: one rescue is handled; more protected regions
  or an ensure need the unboxed locals reboxed at each region's edges.
- **A Float returned by a block to a loop other than the inline `sum`, `inject` and `map`**: for example `each` with an
  accumulator in an upvar of a program method's block, or `select`'s and `count`'s block values.

### Objects and frames

- **Scalar replacement**: an object that does not escape kept as its instance variables in registers, with no object at
  all. The stack objects of the plan are a step towards it; vec and nn would gain on the field reads and writes.
- **Stack objects in blocks with a nested block, in bodies with a catch table, and in a main program that makes a
  closure**: these frames now keep their objects on the heap.
- **The 4-byte value of a 64-bit target**: the stack-object and return-slot paths assume a value as wide as a pointer.
- **`BLOCK` values reused**: a `BLOCK` (as opposed to a `LAMBDA`) made again at the same site still allocates a new
  closure each time.
