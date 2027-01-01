# Lean LCNF to Path B IR (first subset)

Status, 2026-11-30: working end to end. `tools/lean/lean_lower` lowers the v0 LCNF dump
(`lean/LeanPathB/Export.lean` documents the format; the real `LCNF.Decl` walk lands there
when a `lake` toolchain is available) to Path-B IR, through `scripts/pathb-qbe-emit.rb` +
`tools/pathb-cg` + `cc`, and the tier (`leanrt_note_call`/`leanrt_tier_try` in
`tests/lean-pathb/runtime/leanrt.c`) specializes hot functions to cached C. Template:
`tools/cpython/` + `docs/notes/cpython-pathb.md`.

## Pipeline

```
.lcnf dump -> lean_lower > module.ir   # S-expr dump, see tools/lean/lean_lower.hpp
    -> IR text (producer "lean-lcnf-<toolchain>")
    -> scripts/pathb-qbe-emit.rb -> QBE IL -> tools/pathb-cg -> assembly
    -> cc -rdynamic with tests/lean-pathb/runtime (leanrt.c helpers, driver.c prints `result`)
```

`lean/lakefile.lean` gains `lean_exe lean_pathb` with root `LeanPathB.Main`. `lean/lean-toolchain`
pins the toolchain; a dump from another toolchain is refused (version check, exit 3).
`-rdynamic` is required: the tier `.so` (`dlopen` `RTLD_LOCAL`) resolves `leanrt_nat_*` /
`leanrt_panic` against the main binary.

## What is lowered

- Values: `Nat` small (63-bit non-negative payload, tag 1), `Bool` (2), `Unit` (3), bignum
  via GMP (6). `LO` is 24 bytes: tag + `a` + `b`.
- Arithmetic (`add`/`sub`/`mul`/`div`/`mod`) calls `leanrt_nat_*`: `__int128` small fast
  path, GMP fallback (`-lgmp`, probed like `BIGNUM=gmp` in `docs/notes/astro.md`),
  wrap without it. Nat `div`/`mod` by zero panics; `sub` saturates at 0.
- Functions: each dump `fun` is one IR function `leanf_K(ret ptr LO, args ptr LO)`.
  Frame slots `loc` (+ `argv` scratch when the fun calls) + `leanrt_init_frame`.
- Calls: args copied to the contiguous `argv` scratch, then tier dispatch:
  `(eval (call void &"leanrt_note_call" F))`, `(call int &"leanrt_tier_try" F dst argv)`,
  fallback to direct `(call void &"leanf_F" ...)` on guard miss (0).
- Tier source: each fun's ops are embedded as `(data "leanops_K" ...)` and registered
  by fun 0's prologue (`leanrt_register_ops`), so the runtime tier compiler can
  specialize without re-reading the dump.

## Tier (2026-11-30; extended: control flow, calls, RC)

Mirrors `lib/ast/nfcast_tier.cpp`: count (`LEANTIER_THRESHOLD`, default 2000) ->
compile C to `$TMPDIR/lean-tier-$uid/t-<hash>.so` (`cc -O2 -shared -fPIC`, `0700` cache
dir semantics: owned, non-group-writable) -> `dlopen` -> entry guards (every param
small-Nat) -> fallback. Inside the body, `__int128` fast paths bail to the generic
`leanrt_nat_*` helpers on overflow, so the tier never miscompiles.

The tier compiler (`tier_gen`) now parses the dumped ops as nested S-exprs and
emits C for the full Nat subset: `const`/`add`/`sub`/`mul`/`div`/`mod`/`eq`/`lt`,
`call` (to boxed `leanf_F`, counted for tiering), `copy`/`inc`/`dec`,
`if`/`switch` (C switch with dump-matching fallthrough, tag-guarded) /
`loop`/`goto`/`label`/`break`/`continue` (goto-based, `continue` runs step first,
like the generic path), and `return`/`unreachable` (panic). Heap ops
(`pap`/`apply`/`extern`/`ctor`/`proj`/`ctag`/`str`/`world`/`tagof`) refuse a
tier version — the C tier cannot provide their RC/heap semantics cheaply, and
the ub fast path bails identically there. Closures specifically stay out: `apply`
needs the runtime dispatch switch plus captured-value ownership the tier's flat
`LO s[]` model does not provide.

RC mirrors the generic path (entry guard keeps params small so no entry incs;
dec-before-write, exit decs + return inc), so tiered code frees exactly like
generic code. Verified: `tier/loop` (loop+copy+if) and `tier/fibcall`
(recursive calls) compile, hit the hash cache on rerun, and match the generic
path bit-for-bit. `LEANTIER=0` disables; `LEANTIER_STATS=1` prints
`compiled/cache_hits/guard_misses/aborts` at exit.

## What is refused (exit 3, "refused: ...")

Each refusal names the construct; `tests/lean-pathb/lower/err/*.lcnf` holds one program per category:

- `not-a-dump`: not a `lean_pathb` LCNF dump (missing `(lcnf header)`)
- `bad-op`: LCNF op outside the subset (`blit` stands for `cases`/`jp`/`pap`/closures)
- `bad-callee`: call of a function outside the module; arity mismatch
- empty module (no monomorphized `FunDecl`s); constants wider than 62 bits (bignum consts)

## Design

- The IR holds the control flow, the frame and the calls. Closure layout, RC counting, bignum
  arithmetic, ctor tags, and panic messages are runtime helpers (`tests/lean-pathb/runtime/leanrt.c`),
  which is how the producer keeps Lean's semantics out of the IR (`docs/notes/pathb-stage2.md` §1).
- `LO` is 24 bytes: tag + `a` + `b` (mirrors `lua54bc LV`; `PV` is 32 bytes because CPython needs 3 words).

## Tests

`tests/lean-pathb/lower/run.sh` (needs `ruby` + `tools/pathb-cg`; GMP when the headers are there):

- `lower/*.lcnf`: exit 0 and stdout must equal the `.want` file.
- `lower/rterr/*.lcnf`: exit 1, and the `.want` panic line must appear on stderr.
- `lower/err/*.lcnf`: exit 3 with `refused:` on stderr and nothing on stdout.
- `lower/tier/*.lcnf`: with `LEANTIER_THRESHOLD=1`: fresh run compiles (`compiled=1`,
  `aborts=0`), rerun hits the hash cache (`cache_hits=1`), `LEANTIER=0` matches through
  the generic path. Covers takeover (`hotcall`: 42) and overflow bailout to GMP
  (`overflow`: 2^63).

## Unboxing (2026-11-30)

`(fun ... (unboxed))` marks all-Nat functions. The lowering emits a second version
`leanf_K_ub(ret ptr long, args ptr long) -> int` running on raw longs: `wadd`/`wsub`/
`wmul` with explicit overflow checks (`lt.s 0` for add, `div`-verification for mul,
saturation for sub, bail on zero divisor), calls via the boxed path with
unbox-or-bail. Overflow or a non-small result bails (returns 0) and the caller runs
the boxed version, so it never miscompiles.

Call sites check arg LO tags at run time (free for slots already known small from
consts) and call `_ub` first, materializing the `LO` on success. Sound by
construction: the ub body only ever sees proven-small values; entry trust is the
checked call site, documented at emission.

Measured (same 2M-call chain): boxed generic 75ns/call, unboxed 27ns/call (~2.8x),
matching Lean AOT's 33ns/call on the loop-variant bench. ub + tier are
complementary: ub for statically-small shapes, the C-tier for dynamically-hot ones.

## General constructors (2026-11-30)

- `(ctor DST TAG F...)` allocates a heap `{rc, tag, nfields, fields...}` (`CTOR`
  tag); `(cstore ...)`/`(cfield ...)` write/read fields by index; `(ctag ...)`
  reads the heap tag as a small int. RC field with inc/dec and cascade free.
- The exporter resolves constructor tags via `env.find?` (`cidx`, `numFields`):
  nullary ctors become small payload consts (enums stay unboxed); fieldful ones
  become heap objects. `cases` dispatches on arm constructor names (robust to
  the erased scrutinee type showing `Nat` for `Bool`), binds fields with
  synthesized `(proj ...)`, and requires totality (`numCtors` check) or an
  explicit default. `.proj` is a flat field load.
- Verified end to end against real 4.14.0 LCNF and Lean's own outputs:
  `describe` (enum switch), `area` (`point`/`rect` with field projection and
  `mul`), `mkShapes` (nested construction): 0/12/12.

## Closures, RC, IO (2026-11-30)

- **Closures/pap/apply**: uniform function values. `(pap DST F ARITY CAP...)`
  allocates a heap `{rc, fn_id, arity, ncaps, caps[]}` (`CLOSURE` tag) and
  `(capture ...)` fills it (inc on capture); `(apply DST FN ARGS...)` unpacks
  and tail-calls the per-module `leanf_apply` switch (each arm ends in `break`;
  unknown ids are `unreachable`, range-checked by the runtime). Saturated
  `.const` refs stay direct calls; partial ones and unknown `.fvar` applications
  (`applyTwice f x`) go through apply. Arity mismatch panics, like Lean.
  Verified: `applyTwice(mkAdder 10,5)+useAdder+papTest` from real LCNF = 46.
- **RC**: every slot holds one owned reference (or UNBOUND); smalls need no
  counting. Entry incs params (frame owns its slots; argv borrows from the
  caller); `(dec S)` before every overwrite releases the old value; `(return S)`
  incs the result out and decs every frame slot. Heap stores (`cstore`,
  `capture`) take ownership (inc + dec of any previous value); freeing cascades
  to fields/caps. Bignums carry their rc in a header (the driver reads the mpz
  via `leanrt_bignum_mpz`). New `(copy DST SRC)` op is an owned move (struct
  copy + inc) used for join-point moves (replacing the old add-zero trick, which
  broke on heap values); `(inc S)`/`(dec S)` are explicit ops for hand dumps.
  ub bodies skip RC (raw longs only: heap ops bail to boxed). `(call DST F ARGS)`
  with `DST` aliasing an arg skips the pre-dec (sound; one leaked ref in that
  rare shape). Verified: `rcmem` loop (100k ctor allocs) holds RSS flat at 10x
  iterations; real program bit-identical with RC on.
- **IO**: World token (`(world)`, unique per call; the driver passes the initial
  world, since IO mains take it as a parameter) + `RESULT_OK/ERROR` payload
  copying + `leanrt_io_monomsnow` + `(tagof)` for casing + `(extern ...)` direct
  runtime calls + `(str ...)` literals via the module string table. General IO now
  works: `EStateM.bind` compiles normally (fvar apply + cases on `Result`);
  `String.append`/`++` (via `instHAppendOfAppend` with a tracked
  `String.instAppend` instance; other `++`s refuse by name), `IO.println`/
  `IO.print` (saturated direct extern, or unsaturated via pap of synthetic
  `__io_*` wrappers taking `[payload, world]`), and `IO.getEnv` (pap of wrapper;
  `getenv` → `ok (some lit)` / `ok none`) map to `leanrt_string_append`/
  `leanrt_io_print*`/`leanrt_io_getenv` externs. Strings are immutable rc-headed
  buffers (shared, freed at zero). `println`/`print` return `Result.ok ((), world)`,
  threading the world through `bind`. Verified end to end against real 4.14.0 LCNF
  (`greet "world"`: prints `hello, world`; `hi`: prints without newline).
  Monad instances compile or erase; `liftM`/composed lifts refuse by name
  (projected bind closures need Lean's typeclass-method representation), as do
  `getStdout`/streams and other actions. `println`/`eprintln`/`print` of a value
  that is not a String apply its `ToString` instance first (`shownSlot` in the
  exporter: the instance is a closure `α → String`); the runtime takes Strings
  only and panics on anything else, since a Bool, a Unit and a small Nat are the
  same word (`tests/lean-pathb/diff/run.sh` compares with Lean's own output). `IO.sleep ms` (saturated direct extern or unsaturated pap of
  `leanrt_io_sleep`, nanosleep with EINTR retry) works; verified by
  `lower/iosleep` (sleeps ~50 ms for 50). Over-applied consts lower to pap+apply.
- **Chars and String.push**: a Char is its UInt32 codepoint (small Nat). `Char.ofNatAux n h`
  (char literals) aliases to `n`; `String.push s c` maps to `leanrt_string_push`, which
  UTF-8 encodes the codepoint (fixtures `strpush`, `strpush_utf8`). `Char.ofNat` is a primitive
  (folded for a literal, `leanrt_char_of_nat` otherwise; see "Self-hosting the IR checker" below).
- **String and Char comparisons** (fixtures `str_eq`, `str_lt`, `char_cmp`): `String.decEq`
  (and `instDecidableEqString`) map to `leanrt_string_eq` (bytewise); `String.decLt` to
  `leanrt_string_lt` (bytewise = codepoint order on UTF-8, a prefix is smaller). Char `=`
  (`instDecidableEqChar`) and `<` (`Char.instDecidableLt`) are the small-Nat `eq`/`lt` ops.
  `Decidable.decide p h` is the identity on `h`. `instBEqOfDecidableEq` picks its compare
  from the instance it is given (tracked by constant name): String, Nat, Bool, Char; any other
  instance, or one passed in as a parameter (a lifted lambda), refuses by name. String literals
  are escaped byte by byte over their UTF-8 encoding. Join points are emitted continuation
  first, then the label and the body (the lowering falls through).
  Known gap: a `do` block with two or more IO actions in `main` (the `EStateM.bind` chain) runs
  to a closure, not to its output; fixtures therefore print one `IO.println` of a built string.
- **Inlining note**: `leanf_apply` arms are direct calls (no tier); leaf inlining
  (`LEAN_PATHB_NOINLINE=1` to disable) skips ub calls. `pap`/`apply`/`extern`/
  `world`/`tagof`/`ctor`/`proj`/`ctag`/`str` bail the ub body to the boxed path —
  these are unreachable in practice (every one sets `notNat` at export, so no
  `(unboxed)` body contains them; the bails are safety nets). `copy`/`inc`/`dec`
  lower to plain moves/no-ops on raw longs.
- **Single-field wrappers need nothing**: LCNF erases newtypes (`unwrapS`/`mkSingle`
  compile to bare `return`, verified in the dump — no ctor/proj emitted), so they
  flow as plain values with zero overhead (`unwrap` fixture). Multi-field small
  tuples (`Pair`, `rect`) stay heap `{rc, tag, fields...}`, matching Lean's own
  representation (`Option.some` must heap-allocate to distinguish from `none`).

## Unboxed chaining + leaf inlining (2026-11-30)

Two call-overhead removals on top of plain ub calls:
- **ub→ub direct calls**: an unboxed body calls an unboxed callee directly on raw
  longs (no LO boxing roundtrip). Sound because `lslots` only ever holds small
  values or the body bailed already; a nested bail propagates via `goto "bail"`.
  Erased (`-1`) positions pass dummy 0s (never read, small by construction), so
  ub→ub works across erased params (`uberased2`). On fib(33) (recursive):
  boxed 200ms → ub→ub 25ms (~8x), vs Lean AOT 19ms.
- **Boxed callers stay boxed on erased args**: taking ub for an erased-arg call
  adds a layer (ub body + boxed rerun) with no Nat work to amortize it —
  measured 2x slower on getD-style forwarders — so `take_ub` stays false there
  and the cheaper direct boxed call runs (`uberased`).
- **Leaf inlining**: unboxed, straight-line callees (≤32 ops, no calls/control
  flow, single trailing return) are pasted at the call site on raw regs, with
  overflow checks jumping to the boxed path like a ub bail.
  `LEAN_PATHB_NOINLINE=1` disables it (debugging). Measured on the 20-op chain:
  54ms → 52ms (~4%; the ub call was already cheap).

## Benchmarks (2026-11-30, x86-64, single core, 2M loop-variant calls, 20-op Nat chain)

| path | time | per call |
| --- | --- | --- |
| Lean AOT (`lake build` binary) | 65 ms | ~33 ns |
| nfcxx unboxed (`(unboxed)` + `_ub`, `LEANTIER=0`) | 55 ms | ~27 ns |
| nfcxx tier, hash-cache hot (`LEANTIER_THRESHOLD=1`) | 74 ms | ~37 ns |
| `lake env lean --run` | 1063 ms | ~532 ns |
| nfcxx generic boxed (`LEANTIER=0`, no ub) | 150 ms | ~75 ns |

The earlier table (8/70/79/129 ms) used a loop-invariant benchmark both compilers
could hoist; the loop-variant form above (`acc := acc + hot i`) is the honest one.
Unboxing closes the gap to Lean AOT on straight chains (~2.8x over boxed). The tier
matches neither extreme: it beats generic ~2x and badly beats `lean --run` on
loop-variant arithmetic, losing only to static unboxing. Tier compile cost is
~45 ms once per new hash, then cached.

Two dispatch lessons already applied: `getenv` reads are cached (they cost ~100 ns
per call through `tier_enabled`/`tier_threshold`), and `leanrt_register_ops` skips
the `strdup` when the same string constant re-registers.

## Not yet

Other IO actions (getStdout/streams/...) beyond bind/println/strings/getEnv/sleep,
`.fun` leftovers that survive lambda lifting (refused by name). Exhaustive switches with explicit dead defaults drop the default
(synthesized unreachable when missing); `.fun` cannot occur (the pipeline runs
lambda lifting before `saveMono`, verified on real output — the refusal is a
safety net). Recursion depth is limited by the C stack, not by Lean's stack: the driver runs the
module on a 512 MiB thread stack (lazily committed), giving about 2.8M boxed and 6.7M
unboxed non-tail frames (was ~43k / ~105k on the 8 MiB main stack). Frame size is the
remaining lever (boxed frames are ~190 bytes: all slots live on the stack).

## Runtime speed-ups (2026-12-01)

Profiled with `valgrind --tool=callgrind` (no `perf` here) on three scaled-up fixtures, generic path
(`LEANTIER=0`): boxed `fib 30` (every call through `leanrt_note_call`/`leanrt_tier_try`), a 5M-iteration
`(ctor)` loop (`rcmem` with a larger count), and a 3M-iteration Nat-add loop in `main`.
Before the change, `leanrt_dec` was 39% of `fib` (its tag switch saved four callee registers before every
small-value dec), `nat_binop` 13%, `leanrt_init_frame` 7%; the alloc loop was dominated by `dec`, `nat_binop`,
`cstore` and `malloc`/`free`.

What changed, all in `tests/lean-pathb/runtime/leanrt.c` (the generated IR is unchanged):

- `leanrt_inc`/`leanrt_dec` test the heap tag and pointer inline; the counting is a non-inlined slow path.
- `leanrt_nat_add/sub/mul/div/mod/eq/lt` have a small-operand fast path that writes `dst` after reading both
  operands (dst may alias an argument). Overflow, bignum, zero-divisor and panic cases still go to `nat_binop`
  and `nat_cmp`, which are now `noinline`.
- Constructor and closure cells with up to 4 slots come from per-size free lists (`cell_alloc`/`cell_free`).
  The module runs on one thread, so the lists are unlocked. Freed cells are kept for reuse, not returned to
  malloc. `valgrind --leak-check` reports them as still reachable, not as lost.
- `leanrt_init_frame` is a `memset` (UNBOUND is all zero).
- `leanrt_tier_try` returns for a cold function before the enable check.
- The no-GMP build compiles again: `BigNum` and `leanrt_bignum_mpz` no longer name `mpz_t` without GMP.
  Before this, `run.sh` failed on machines without `gmp.h`, though it advertises the wrap fallback.

Interleaved A/B, original `leanrt.c` from `HEAD` vs new, same IR, best of 9 wall-clock:

| workload | before | after |
| --- | --- | --- |
| boxed `fib 30` (generic) | 101 ms | 90 ms |
| 5M ctor allocations | 149 ms | 94 ms |
| 3M Nat adds in a loop | 24 ms | 12 ms |

Outputs are unchanged (832040, 35000000, 4499998500000). `tests/lean-pathb/lower/run.sh`: 35 programs
match. Memcheck is clean on the closure, ctor, ctorfield and rcmem fixtures.

Second round (same day): the two per-call dispatch calls (`leanrt_note_call` + `leanrt_tier_try`) are one
`leanrt_call_try` from the lowered IR, and `scripts/pathb-qbe-emit.rb` `s_copy` turns a constant copy of 8 to
32 bytes (a 24-byte `LO`) into word loads then word stores, all loads before the first store, so an overlapping
copy still moves like `memmove`. The emitter is shared with mrbbc, mpy and squirrelbc; their suites skip here
(no mruby, mpy-cross or Squirrel build), and `tests/pathb/run.sh` passes. Combined A/B against the first-round
runtime and emitter, same IR shape, best of 9:

| workload | original | now |
| --- | --- | --- |
| boxed `fib 30` (generic) | 106 ms | 74 ms (−30%) |
| 5M ctor allocations | 149 ms | 92 ms |
| 3M Nat adds | 24 ms | 13 ms |

Remaining cost, from callgrind on `fib`: `leanf_1` 44% (frame setup, a `dec` per slot on every return, argument
copies), `leanrt_dec` 20% (26 out-of-line call sites), the frame `memset` 7%.

Not done, and why:

- Frame slot reuse. Every return decs all frame slots, so the cost grows with the number of LCNF locals, not with
  the live ones. Reusing slots needs liveness over the LCNF body (and a dec at each last use), which is a
  lowering rewrite of its own. Skipping only the slots no op writes is cheap but helps little on `fib`.
- Inlining the `leanrt_dec` tag test into the IR. A small value would save a few instructions out of about
  fourteen per call, too little to justify the extra IR at every dec site.

## Lean AOT comparison, tail calls, liveness (2026-12-01, third round)

Reference: Lean 4.14.0 (the pinned toolchain at the time) compiled through its own C backend, `lean -c` plus
`cc -O2`. Workloads are real Lean sources (`fib 32`, a 3M-step tail loop, 5M constructor allocations
through `@[noinline]` helpers); the LCNF dumps come from `LeanPathB.Export.exportLeanPathB` (run with
`#eval` from a file that imports `LeanPathB`). Times are best of 9, wall clock, including process start.

| workload | Lean AOT | this runtime |
| --- | --- | --- |
| `fib 32` | 65 ms | 19 ms |
| 3M tail loop (`loopSum`, unboxed) | 65 ms | 5 ms |
| 5M ctor allocations (boxed) | 65 ms | 300–330 ms |

Outputs match AOT on all three. The fib and loop rows use the unboxed twin, where the native
integer code wins; the allocation row runs the boxed path with calls and heap cells, where we are
about 5x slower. That row is the open gap.

What changed to get there:

- **The exporter never marked Bool cases unboxed.** `emitCases` called `notNat` on every Bool switch, so
  `if n < 2 then ...` kept the whole function on the boxed path. The switch is on a small 0/1 from
  `lt`/`eq`, so the mark is dropped; Bool constants and returned Bools still set it. Before this, real
  programs never reached the unboxed twin, and the earlier unboxed numbers came from hand-written fixtures.
- **Self tail calls are jumps.** A call to the same fun whose result is returned at once becomes a
  `goto` to a label after the parameter copies. The boxed path stages the new arguments in `argv` with
  their own references, releases the old parameters, moves the staged values in, and jumps; the unboxed
  twin reads all arguments before storing (a parallel assignment). Before this, the allocation loop
  recursed 5M boxed frames, about 950 MB against the 512 MB driver stack, and crashed.
- **Liveness-based release (boxed path).** `live_op`/`live_block` compute live sets over the structured
  body. A value is released where it dies (after its last read, or right after a write nobody reads), each
  If/Switch arm releases what it does not use on entry, and a return releases only its own slot instead of
  every frame slot. A release clears the tag so a later overwrite or tail reset cannot release twice, and
  known-small slots are skipped. Functions with loop, goto/label, break/continue, or explicit inc/dec keep
  the old scheme (the analysis is not defined for them). Effect on the measured workloads is within noise
  (fib 19–20 ms, alloc 300–330 ms): the frame is still one slot per LCNF local, so slot reuse (coloring
  the live ranges) is the part that would shrink frames, and it is not done.

Verification: `tests/lean-pathb/lower/run.sh` passes 38 programs, including three new fixtures generated
from Lean (`exp_tail`, `exp_pick`, `exp_arms`) with AOT output as the expected value. valgrind memcheck with
leak checking is clean on the closure, ctor, ctorfield, rcmem and the three new fixtures.

Open gaps, in order of cost:

- Boxed call and allocation path (5x on the allocation row): per-call frame setup, `leanrt_call_try`,
  `malloc` cells beyond the 4-slot pools, and `dec` calls on every small value.
- Frame slot reuse (coloring the liveness ranges), which shrinks boxed frames and the init.
- `scripts/pathb-qbe-emit.rb` still lowers `(copy)` of other sizes through `memmove`.

## Later rounds (2026-12-01 to 12-02): status and gaps

Done since the third round, in merge order: one-word values with per-slot allocas (promoted to registers by
QBE); word-valued helpers for Nat, constructors, fields, tags and free; a word calling convention was tried and
not kept (it cut instructions, not time, because of the out-of-line hot check); in-place arguments only for
borrowed parameters (consecutive frame slots are not consecutive addresses); inline small-Nat add and sub; inline
constructor field reads; inline constructor allocation from the free list for one to four fields; tier call
counts inline, with a per-function threshold (a function the tier gave up on is never hot again); a
small-function inliner before lowering (straight-line callees of at most 16 ops, one round; the tier section of the
suite runs with it off, since it tests takeover of a called function); a bignum leak fixed (a non-call op was
taken for a self tail call); memcheck with full leak checking on every fixture.

Measured now (`tests/lean-pathb/bench/run.sh`, Real.lean: a binary tree, a list pipeline and a structure fold, all
with outputs checked against Lean AOT on the same source; best of 5, wall clock):

| program | Lean AOT | ours |
| --- | --- | --- |
| tree (200k inserts, sum and depth) | 85 ms | 135 ms |
| list (400k map, filter, fold) | 89 ms | 122 ms |
| acc (400k structure fold) | 84 ms | 55 ms |

Allocation microbenchmark (a loop building and reading constructor pairs): 1.57B instructions against Lean AOT's
1.06B (callgrind, instruction counts only; no wall-clock figure is recorded for this one). About 85% of the
instructions are in the loop body and 14% in `free_obj`.

Open gaps, in rough order of payoff:

- Escape analysis (frame cells) was tried and dropped; the numbers are below so the next attempt starts here.
  A constructor whose slot class (its slot plus the slots it reaches by copies) is only read by proj, ctag and
  tagof, and is never passed, returned, stored, branched on or inc/dec'd, can be built in a frame cell with a
  real count. The count reaches zero at a release, and the cell's fields are then released in place instead of
  the cell going back to the pool. Measured on the allocation loop (callgrind Ir, baseline 1,565M):
  - frame cells with the coloring constraint that gives each class slot its own color: 1,655M (worse);
  - the same with class slots kept apart from non-class slots only: 1,600M (worse);
  - the cell without any coloring constraint (unsound: a heap slot could share a class color): 1,530M (-2%).
  The frame setup costs about what the pool pop it replaces costs, and the free path saves about 20 instructions
  per iteration; the rest of the loop is reference counting and the copy/proj shape the inliner leaves behind.
  Any retry has to remove the coloring cost (for example, a per-op release decision instead of per-slot) and
  show a gain on Real.lean as well.
- Reference-count checks in loop bodies: each release and increment expands to several branches, and values the
  liveness pass knows are bound need no zero check.
- Owned parameters in self tail loops: they are released and re-taken on every iteration; borrowing them where the
  body never retains them would avoid that.
- The generic free path recurses through fields; leaf cells with scalar fields could go straight back to the pool.
- The tree benchmark is the largest gap (1.6x): its cost is in the call and constructor shape of recursive
  functions that are too large to inline, so the fixes above apply there too.

## Reuse at constructor boundaries (tried, not kept)

Lean's reset/reuse was tried in a form that needs no ownership change: before a constructor of n fields, a slot
that dies at that point is released into a token, the cell is kept when its count is 1, its kind is CTOR and it
has n fields, and the constructor takes the cell in place. Measured with callgrind (outputs unchanged):
tree 1,666M -> 1,731M, list 861M -> 868M, allocation loop unchanged. The hit rate is near zero on the tree
benchmark: `Tree.insert` takes its tree as a borrowed parameter, so the old path is released by the caller, not at a
constructor boundary. Reuse pays only where the reference is owned in the function that rebuilds the constructor,
which needs ownership inference for parameters (Lean's borrow inference) and a token that survives the recursive
call. The free path was also tried with the heap check inlined (0.6%, not kept).

## Self-hosting the IR checker, and ownership (2026-12-06)

`lean/Main.lean`, the `nfcxx_ir` tool (`check`, `ast`, `roundtrip`, `print`, `run`) with all of `lean/NfcxxIR`, now
builds through this pipeline: `scripts/lean-pathb-run.sh -o OUT lean/Main.lean main` exports it (Lean's kernel checks
every theorem of the modules on the way, the speculation model's included), lowers it, and links it. A command-line
`main : List String → IO UInt32` ends the process as a Lean executable does: the UInt32 is the exit status, and an
error is printed as `uncaught exception: ...` with status 1 (`leanrt_io_main_exit`). The run script also passes
arguments after the entry to the program.

`tests/lean-pathb/selfhost/run.sh` runs every command on both builds, the one lake makes with Lean's C backend and the
one nfcxx makes, and requires the same stdout, stderr and exit status: `check`, `ast`, `roundtrip` and `print` over the
97 goldens of `tests/pathb-ir`, `check` over `lean/tests/bad`, `run` over every function of `lean/tests/sem`, the usage
errors and a missing file (439 runs). `SELFHOST_TIME=1` also times `check` over all goldens. Like
`tests/lean-pathb/proofs/run.sh` it needs `lean` and `lake` and skips without them; neither is in the CI matrix. File errors from the
runtime carry the text `IO.Error.toString` gives for the errno Lean's runtime decodes (`no such file or directory
(error code: 2)\n  file: F`).

The first self-hosted build worked but was unusable on real inputs: `check` of `vla.ir` (66 KB) took 1.45 s and 1 GB,
and the 2 MB goldens were killed for lack of memory (`thread_local_init.ir`: 13.6 GB). Each change below, measured on
the self-hosted checker:

- **Ownership (Lean's borrow inference).** The cause was the calling convention: callees borrowed `argv` and inc'd
  every parameter they owned, so an Array threaded through a non-tail call (the tokenizer's accumulator, through the
  `Except` bind closure) always had a count of two, every `push` copied it, and every level of the recursion kept its
  own copy: quadratic memory. Now each parameter is borrowed or owned (`infer_param_borrowed`, a fixpoint over the
  module: owned when the body writes it, or passes it to an owned position of a callee, to an `apply`, or to a helper
  that owns its arguments). For an owned position the caller moves a value that dies at the call (its slot is cleared)
  and incs any other; the callee takes it without an inc. `apply` is `leanrt_apply_own`, which consumes the closure and
  the arguments like `lean_apply_n`: the captures move out of an exclusive closure. The `leanf_apply` arms release
  what a callee only borrows; the tier's generated calls inc their arguments and go through `leanf_apply`; the runtime's
  own callers keep the borrowing `leanrt_apply`. `vla.ir`: 0.077 s and 23 MB; the 2 MB goldens run.
- **In-place String.push and String.append.** Strings carry a capacity, and the two helpers own their arguments like the
  Array helpers, so an exclusive string grows in place (by doubling).
- **Liveness through join points.** Functions with `goto`/`label` (the exporter's join points, always forward jumps to a
  label later in an enclosing block) kept the release-at-return scheme, so nothing was moved in them and `lexAtom`'s
  string was shared at every `push`. The liveness pass now records the live set at each label and gives it to the
  gotos, so these functions get the move-at-last-use scheme and slot coloring. The arms of an If/Switch now start from
  the small-slot knowledge before the branch, not from the previous arm's.
- **`Char.ofNat`.** Char literals reach the code as `Char.ofNat n`, which ran as a function at every comparison (12% of
  the checker), and its invalid-code-point branch built a heap constructor instead of `'\0'`. It is a primitive now:
  folded to a constant when the argument is a literal, else `leanrt_char_of_nat`.
- **Switch dispatch in the emitter.** `scripts/pathb-qbe-emit.rb` compared a switch's cases one by one, so a call
  through `leanf_apply` (about 600 arms here) walked hundreds of compares. More than six cases are now a binary search on
  the signed case values at the scrutinee's width (shared with the other Path B producers; checked directly with
  negative and extreme 32- and 64-bit keys).
- **Page-local cell pools.** With one LIFO list per size, the cells of a large structure freed in one sweep came back
  scattered over the heap, and every later pass over new data missed the cache: six 2 MB goldens in one process took
  1.6x their time one by one, with the instruction count exactly linear. Cells now live in 8 KB pages per size class,
  each with its own free list; the current page lends its list to the exported head the lowered code pops inline, and
  a page with a quarter of its cells free is queued for reuse. Up to 1024 frees from other pages still go on the head
  between two refills, so a cell freed and allocated again at once (a path copied by a persistent update) stays hot.
  Every constructor cell now comes from the pool (`ctor_cell`), since the pool finds a cell's page by its address.

| `nfcxx_ir check` | before | after | lake (Lean AOT) |
| --- | --- | --- | --- |
| `vla.ir` (66 KB) | 1.45 s, 1012 MB | 0.027 s, 14 MB | 0.010 s, 12 MB |
| `thread_local_init.ir` (2.3 MB) | 13.2 s, 13.6 GB | 0.73 s, 312 MB | 0.24 s, 120 MB |
| all 97 goldens, one process | killed | 4.2–4.4 s, 319 MB | 1.3–1.4 s, 130 MB |

Instructions on `vla.ir` (callgrind), after the ownership change: 322M; `Char.ofNat` 268M; join-point liveness 238M;
binary switch 222M. `tests/lean-pathb/bench/run.sh` on this machine, best of 5 against the previous commit: tree
119 → 111 ms, list 89 → 73 ms, acc 43 → 45 ms (Lean AOT about 85 ms on each). The lowering changes alone took tree to
97 ms; the page pools give back part of that for the cache behaviour above.

Then, per character of the lexer (`lexAtom`, `lexString`, `tokenize`: almost half of a `check`):

- **Scalar facts through copies and join points.** The lowering knows which slots hold a scalar (constants, comparison
  results). A `copy` now keeps that knowledge (and its unboxed value), and a label keeps what holds on every goto into
  it and on the fall-through edge (each label's gotos are counted first, so a label reached by one not yet emitted
  forgets everything as before). Bool and Unit constants count as scalars too.
- **Comparisons against a known scalar.** `c == 'x'` was two tag tests, two unboxings and a compare, with a helper
  call for bignums. When either side is a known scalar it is one word compare (bignums are normalized above the
  scalar range, so one never equals a scalar), and `<` on two known scalars compares the tagged words. An `if` or
  `switch` on a known scalar skips its tag test.
- **Moves into constructors and self tail calls.** A constructor field whose slot dies at the constructor moves into
  the cell (no inc, then a dec for the slot); the empty-list path takes an uninitialized cell from the runtime
  (`leanrt_ctor_cell_v`) so both paths share the field stores. A self tail call moves an argument named once out of
  any owned slot, parameter slots included (the coloring reuses those for locals, which had kept the accumulator of
  `lexAtom` out of the earlier rule).
- **Known constructors.** After a projection from a slot succeeds (the helper panics on anything else), later
  projections from it skip the shape test until the slot is written or control joins.
- **Runtime.** The cell pool's push and pop are inlined into `free_obj` and the allocating helpers (the page refill
  stays out of line). A string grows to at least 32 bytes, and a copy of a shared one gets the same room, so building
  a short atom by pushes reallocates once instead of at every power of two. A string literal is one object per
  literal, made on first use and kept in a static slot, with a count that never reaches zero: every evaluation of a
  literal had been a `malloc` and a copy.

`vla.ir`: 238M → 196M instructions. `thread_local_init.ir` best of 5: 693 → 597 ms (lake 215 ms), 319 MB. The bench:
tree 111 → 96 ms, list 73 → 78 ms, acc 45 → 44 ms (Lean AOT 84–86 ms).

- **Deferred projection counts (Lean's expanded reset).** Matching a list cell projected its head and tail with an
  inc each, and dropping the cell then decremented both again inside `free_obj`. Now a projection from an owned,
  non-pending constructor slot X leaves the field uncounted ("pending") while it is only read (compared, tested,
  copied, passed to a borrowed position, a non-owning extern). Anything else that would consume the field or change X
  first emits the deferred inc, as do gotos, labels, returns, loops, self tail calls and branches that fall through.
  Released with fields still pending, X is split: exclusive, its cell is freed without touching them
  (`leanrt_ctor_free_keep_v`, which decs only the other fields); shared, they are inc'd and X is dec'd. A pending
  field released first drops nothing. Each branch arm starts from the pending set before the branch.
  `thread_local_init.ir`: 6.70G → 5.79G instructions; the tree bench 96 → 83 ms (Lean AOT 83 ms).

- **A 16-byte constructor header.** A constructor carried its tag and field count in two words after the 16-byte
  `{rc, kind}` header, so a cons cell took 48 bytes (Lean: 24). The kind is now 16 bits, and the field count (16
  bits) and tag (32 bits) share its word; the fields start at 16. The lowered code writes that word whole when it
  builds a cell and masks it to test the kind or read the tag. Other kinds keep their layouts (the header is still
  16 bytes). `thread_local_init.ir`: 600 → 540 ms, 319 → 273 MB; the bench: tree 79, list 68, acc 35 ms (Lean
  AOT 83–91 ms).
- **`Except.bind` continuations inlined at tail position.** The checker's parser is a chain of `Except` binds:
  `call d Except.bind ma f; return d` with `f` a closure built just before. Each such bind recursed through
  `leanf_apply`, one native frame per token, so the stack peaked at 155 MB and every step paid a closure allocation
  and an indirect call. `inline_small_calls` now rewrites that shape to `ctag t ma; if t (proj v ma 0; <f's body>)
  (else return ma)`: the closure is gone and the continuation runs in place (its body is renamed into fresh slots
  and labels; a body over 80 ops, or with loops or RC ops, becomes a direct call to `f` instead). Up to 64 rounds
  per function, so nested binds flatten too. `LEAN_PATHB_NOINLINE_BIND=1` turns it off.
  `thread_local_init.ir`: 600 → 400 ms, 273 → 118 MB peak (Lean: about 220 ms, 120 MB).
- **Join points copied into their gotos, scalar-only slots, tagged switches.** A label whose tail is small (24
  ops) and ends its block is copied into each goto (`dup_joins`; `LEAN_PATHB_NODUP_JOIN=1` turns it off), so the
  facts tracked per path survive it: `lexAtom`'s `isSpace c || c == '(' || c == ')'` joined before the push, and the
  meet there gave up the deferred counts of the list cell, so every char inc'd the tail and freed the cell through
  `free_obj`. A slot whose every definition is a constant, a comparison, a constructor tag or a copy of one is
  scalar everywhere (`compute_always_small`); the facts that reset at joins and loop heads start from those slots,
  and the slot coloring only merges them with each other. A switch on a known scalar matches the tagged word
  (case K is 2K+1). `eval_order_calls.ir`: 3.95G → 3.65G instructions (Lean: 1.58G). Tried and dropped: pushing
  an exclusive cell on the free list inline instead of `leanrt_ctor_free_keep_v` (7% fewer instructions, 6%
  slower: the runtime's page bookkeeping keeps allocation sequential; with a page check it was neutral), and
  switching on a comparison's 0/1 directly (more instructions after QBE).

- **`String.push` inline, cleared slots known empty.** A push of an ASCII char onto a string the op owns outright
  (the slot dies there) with room left stores the byte inline; a shared string, a full one or a wider char takes
  `leanrt_string_push`. A slot cleared by a move or a release counts as holding nothing until its next definition,
  so the release before a later write or at a self tail call is skipped. `eval_order_calls.ir`: 3.65G → 3.57G
  instructions. Tried and dropped: inlining small scalar functions with branches (`isSpace`) at their call sites:
  the join after the inlined body gave up the deferred projection counts (+0.2G instructions).
- **Freeing.** Dead pure ops are dropped before lowering (`drop_dead_ops`; `LEAN_PATHB_NODCE=1` keeps them): a
  closure, constant, literal, constructor, copy, comparison or tag read whose slot is never read, and an unused call
  of a builder function (straight-line, made of such ops). parseExpr and parseItems built two closures per call and
  never used them (a bounds test and the GetElem instance): 1.4M closures allocated and freed on a 2 MB input.
  Strings up to 32 bytes come from a cell class of their own instead of malloc (`str_alloc`/`str_free`; a pooled
  string has `h.nfields == 1` and moves to malloc when it outgrows the cell). `leanrt_ctor_free_keep_v` handles
  the usual case (every field taken, a pooled cell) as a leaf, and `free_obj` returns closure cells inline. Arrays
  grow to at least 8 slots, and `String.data` skips the UTF-8 decoder for ASCII bytes. `eval_order_calls.ir`:
  3.57G → 2.79G instructions; `thread_local_init.ir`: about 360 → 292 ms (Lean: 209 ms).
- **Scalar results, cell reuse, fused tests, inlined predicates.** A fun whose every return is scalar-only is found
  module-wide (`compute_ret_small`), so its call results are scalar-only slots too; such a result goes through a
  scratch slot (`cres`), so the slot's address never escapes and QBE keeps it in a register, and the raw `lr`
  shadow slots of boxed bodies (never read) are gone. A dying constructor whose fields were all taken hands its cell
  to the next constructor of its size in the same run of ops (Lean's reset/reuse; `rtok<n>`, checked at run time:
  rc 1 and the field count; `LEAN_PATHB_NOREUSE=1` turns it off). `arr[i]?` matched at once (`get_opt`, `ctag`,
  `switch`, `proj`) becomes a bounds test and a get that borrow the array (`fuse_get_opt`): no Option cell, no
  inc/dec of the array. A comparison read at once by a switch, or a comparison of such a flag with `true`, branches
  on its bool (`LEAN_PATHB_NOFUSE=1`). Every non-parameter slot is known empty at the loop head, a self tail call
  stages its arguments in registers and skips releasing an emptied parameter. In a `ctag` switch the arms trust the
  typed IR: a projection skips the shape test, `ctag` reads the header without checking the kind, and the inline
  `String.push` tests only the count, the room and ASCII-ness, as Lean's C code does (`LEAN_PATHB_PROJ_CHECK=1`
  restores the tests). Unboxed funs made only of constants, comparisons, copies and branches (`isSpace`) are
  inlined at their calls (`inline_pure`; `LEAN_PATHB_NOINLINE_PURE=1`); their labels are transparent: the
  deferred projections around them stay deferred, and the lowering checks that every edge into such a label
  carries the same ones (the earlier attempt flushed them at the join). `eval_order_calls.ir`: 2.79G → 1.80G
  instructions (Lean: 1.58G); `thread_local_init.ir`: 317 → 244 ms (Lean: 229 ms, so about 1.07x). Tried and
  dropped: freeing an exclusive cell inline when it lies in its class's current page (most freed list cells lie in
  older pages: more instructions).
- **Tag tests, inline array reads, tagged constant arithmetic.** An `if` on a constructor tag (the inlined
  `Except.bind`) gets the same facts as a switch on it: a tagged-word test and projections without the shape test;
  a comparison read at once by an `if` branches on its bool. The fused `arr[i]?` reads the Arr layout inline (size
  at 16, elements at 32). `n + c` and `n - c` with a small constant `c` just set work on the tagged word (a carry
  out of the word, or a word at most 2c, takes the helper or saturates). With `CELL_HOT_FREES` 0 the free path no
  longer keeps the hot-free count. `eval_order_calls.ir`: 1.80G → 1.69G instructions; `thread_local_init.ir`:
  308 → 224 ms against Lean's 218 ms in the same run (about 1.03x).

- **Apply table, array and string capacities.** A closure call went from `leanrt_apply_own` through `leanf_apply`,
  a switch over every function id that QBE turns into a chain of about ten compares, and copied the captures with a
  `memcpy` call. The module now also emits `leanf_apply_tab` (entry k is `leanf_k`, or a wrapper releasing what it
  borrows), which the runtime calls through (weak: a module without it still takes the switch), and the exactly
  saturated case copies its few words inline. An empty array (`Array.mkEmpty`, `#[]`) starts with room for 8, since
  glibc's `realloc` on the first push cost about 350 instructions; and strings come from pooled classes of 32, 128 and
  480 bytes (a printed line grows through them), so only longer ones reach `malloc`, `realloc` and `free`.
  `eval_order_calls.ir` roundtrip: 1.67G → 1.48G instructions (Lean 1.37G), check 1.69G → 1.50G (Lean 1.58G). Over
  every golden, best of 3, against the lake build: check 1578 vs 1793 ms, print 1030 vs 1252, ast 1237 vs 1353,
  roundtrip 1516 vs 1552; peak RSS on `thread_local_init.ir` 119 MB (Lean 124 MB).

- **Raw-tag switches, shared capture-free closures.** A `ctag` whose only remaining reader is the switch right after
  it hands the switch the raw tag (a scalar's payload or the header's tag, through the scratch slot `rtag`), so the
  tag is neither boxed nor compared as a tagged word (`LEAN_PATHB_NORAWTAG=1` turns it off). A `pap` with no
  captures (a function passed as a value, such as `render` to `List.map`) allocated a closure at every evaluation; it
  now takes one shared closure per function (`leanclo_K`, made on first use with a count that never reaches zero,
  like string literals; `LEAN_PATHB_NOSHARED_PAP=1` turns it off). `eval_order_calls.ir` roundtrip 1.48G → 1.42G,
  check 1.50G → 1.46G.

What remains of the gap to Lean AOT on the checker: the lowered code of the lexer and parser (`lexAtom`,
`tokenize`, `lexString`, `parseItems`, `parseExpr`: about 0.6G instructions against Lean's 0.3G; every slot write
still goes through memory and every value is a tagged word), while the runtime side (allocation, freeing, string
building) now costs less than Lean's (`lean_dec_ref_cold`, `lean_free_small` and `lean_alloc_small` alone are
0.58G there).

## Library entry (2026-12-22)

A module can be linked into a host program instead of the driver. `scripts/lean-pathb-run.sh -l OUT.so FILE ENTRY`
builds a shared library from the lowered module and the runtime (compiled `-fPIC`, linked `-Bsymbolic`: the QBE
assembly calls the runtime directly and addresses its data RIP-relative). `ENTRY` must have type `String → String`.

- The exporter gives such an entry a wrapper as fun 0 (`__entry_str`, like `__entry_io`): it takes the argument from
  the extern `leanrt_lib_arg` and returns the entry's result.
- The host calls `char *leanrt_call_string(const char *in, size_t n, size_t *out_len)` (`leanrt.h`) and frees the
  result with `leanrt_free_string`. Each call runs `leanf_0` on its own thread with the driver's 512 MiB stack; calls
  are serialized by a mutex (the runtime's pools are not locked); the tier is off, so no C compiler runs inside the
  host.
- A panic during a call ends the call's thread, not the process: `leanrt_call_string` returns NULL and
  `leanrt_last_panic` gives the message. What the call had allocated is not freed.
- `leanrt_call_string_here` is the same call on the caller's stack: no thread is started, and a panic comes back by
  `longjmp`. It is for many small requests whose recursion is known to be shallow (the proved arithmetic, below: 9 us
  a call against 71 us on a thread). There is no 512 MiB stack behind it.
- Under the driver the same entry takes the first command-line argument (or the empty string) and prints its result.

`String.toNat?` and `String.toInt?` were compiled only with GMP, so a program using them did not link on a machine
without `gmp.h`. They are now always there, and read a number of any size.
`lean-pathb-run.sh` now prints Lean's output when the export fails (a refusal went to `/dev/null`).

First user: the proved autograd (`lean/Autograd`, `lean/README.md`), `tests/lean-pathb/autograd/run.sh`.

## Instance parameters, panics, and the tier counters past 256 functions (2026-12-23)

`tests/lean-pathb/selfhost/run.sh` had stopped passing: `lean/NfcxxIR/Poly.lean` uses `List.head!`, and the exporter
refused it. Three things were behind that.

- **Definitions that keep an instance parameter.** `LCNF.compile` returns nothing for a definition with an instance
  argument: `toMono` deletes it as a template the specializer has used up. But `Inhabited` is `@[nospecialize]`, and
  the specializer looks for the body of an imported definition in its own module, where this toolchain saved none,
  so the call `List.head! _ inst l` was left with nothing to call. The exporter now compiles such a definition
  itself with the same passes minus the deletion (`compileKeepInst`): the instance is an ordinary parameter (for
  `Inhabited`, the default value). An imported one takes this path at once; a definition of the module being
  exported still gets the second export first. `head!`, `getLast!`, `back!` and the like work.
- **`panic`.** `panicCore` is a primitive (`leanrt_panic_msg`): it prints the message on stderr and returns the
  default, as Lean does (`PANIC at List.head! Init.Data.List.BasicAux:58:12: empty list`). This is not
  `leanrt_panic`, the runtime's own fatal error.
- **Tier counters.** The lowering counts boxed calls inline in `leanrt_tier_calls[K]`, an array of
  `LEAN_TIER_MAXFNS` (256) entries, and did so for any function index: a tier-eligible function numbered 256 or
  more wrote past the array (and past `leanrt_tier_hot_at`), which corrupted the runtime's state. The checker had
  never had such a function there; the seven functions `head!` brought in moved one across. Such a function now
  takes the direct call (the runtime never tiered it anyway).

Fixtures: `runHeadBang` and `runHeadPanic` in `tests/lean-pathb/proofs`; the self-hosting run covers the counters.

## Source bundle (2026-12-23)

`scripts/lean-pathb-run.sh -s DIR FILE ENTRY` stops before the C compiler and writes `DIR/module.s` (the module's
assembly, for the architecture of the machine it ran on, named in `DIR/ARCH`), the runtime's sources in their
relative places, and `DIR/build.sh OUT.so`, which needs a C compiler only. This is for building the library of a
`String → String` entry inside a container that has no Lean, Ruby or QBE and an older C library than the machine
that ran the front end (a manylinux wheel build: onnxsim ships the proved autograd this way). The bundle is built
without GMP. `tests/lean-pathb/autograd/run.sh` builds one with an empty environment and compares its answers.

## Portable C (2026-12-23)

QBE writes assembly for x86-64, arm64 and riscv64, one object format at a time, and only the Linux output has ever
been run. `scripts/lean-pathb-run.sh -c DIR FILE ENTRY` is the route to everything else: it writes the lowered module
as C (`DIR/module.c`), the runtime, and a `build.sh` that makes the shared library with whatever `CC` is.

- **The emitter** (`scripts/lean-pathb-c-emit.rb`) covers the subset of the IR the Lean lowering writes, not the IR.
  An integer register is an `int64_t`, a pointer register a `void *`, a slot an `int64_t` array, arithmetic wraps
  through `uint64_t`, and every call of the runtime goes through the prototype in `leanrt.h`. That last point is what
  WebAssembly needs: there a call whose argument types do not match the callee's traps, so "an int64 where the callee
  takes a pointer" is not a harmless sloppiness as on the native ABIs. `leanrt.h` therefore declares every function
  the lowering can name (91 were missing), and the suite compiles with `-Werror=implicit-function-declaration`.
- **`LEAN_PATHB_PORTABLE=1`** (set by `-c`) makes `lean_lower` leave out the two things that read the runtime's
  tables with an 8-byte word: the tier counters, and the inline pop from the constructor free lists, whose links are
  pointers. Everything else the lowered code touches directly has fixed-width fields.
- **The runtime.** Integers shared with the lowered code are `lrt_word` (`int64_t`) where they were `long`, which is
  32 bits on Windows and wasm32; `Arr`'s size and capacity were `long` too, and the lowered code reads the elements at
  offset 32. `-DLEANRT_PORTABLE` drops the tier (fork, exec, dlopen) and the POSIX-only calls (`posix_memalign`,
  `nanosleep`, `clock_gettime`). A library call runs on a POSIX thread, on a Win32 thread (`_beginthreadex`, the
  same 512 MiB reservation), or, with `-DLEANRT_NO_THREADS`, on the caller's stack with `setjmp`/`longjmp` for a
  panic (WebAssembly).

What has been run: the bundle built natively (with a thread and without) and for wasm32 with the WASI SDK under
node answers every case of `tests/lean-pathb/autograd` like the QBE library; for Windows it cross-compiles with
mingw-w64 and links to a DLL that imports `KERNEL32.dll` and `msvcrt.dll` only, and has not been run (Wine does not
start in the container this was written in). It has not been compiled for macOS: nothing in it is specific to
Linux, but that is all that can be said. `tests/lean-pathb/autograd/run.sh` does the native builds always, the
Windows cross-build when `x86_64-w64-mingw32-gcc` is there, and the wasm32 run when `WASI_SDK_PATH` and node are.

### Depth without a thread

Without a thread the call's depth is the caller's stack, and in WebAssembly that is the engine's call stack, about a
megabyte and not ours to enlarge. The first run of the proved autograd inside Pyodide (Emscripten side module,
loaded with `ctypes`) answered the 20 small cases and then took the interpreter down with "Maximum call stack size
exceeded" on a CNN with 96x96 feature maps; natively that case needed between 4 and 8 MB. Four causes, each fixed at
its source:

- **`@[csimp]` was not applied.** The LCNF pipeline of Lean 4.14 does not apply it (the old code generator does), so
  the exporter compiled the structurally recursive `List.map`: a frame per element. `Export.lean` now sends a call of
  a constant with a `@[csimp]` replacement to the replacement (`csimpDecls`; `LEAN_PATHB_NOCSIMP=1` turns it off).
  This is for every Lean program, not the autograd alone. The big CNN went from over 4 MB to under 128 kB.
- **A function updated n times is n closures.** The adjoints were a `Nat → Option Nat` updated with `upd`; a lookup
  then walks the chain with a frame per update. They are a list now (`St.tab`, `tabGet`), and `setAdj_adj` says the
  lookup is the same function, so the proofs changed in three lines.
- **`bwd` is a fold from the right.** `bwdLoop` is the same sweep over the reversed program, `bwd_eq_bwdTR` proves it
  equal and is `@[csimp]`, so the compiled code is the loop while `backward_correct` stays a statement about `bwd`.
- **The unproved walks of `Text.lean`** (`parseLines`, `parseTable`, `codeLines`, ...) built their results as
  `x :: recursive call`; they use an accumulator now.

`tests/lean-pathb/autograd/run.sh` holds the build without threads to a 256 kB stack for every case, a chain of 3000
nodes and a table of 50000 entries.

### Size

After depth, time: a chain of 20000 nodes took 85 s, because everything was a list. Measured with gprof on the
portable C build (`LEANPATHB_WORK=DIR` keeps `out.lcnf`, which names `leanf_K`), the time was in `List.append`, in
freeing the copies, and in `List.get?`, some ten of each per node. What changed:

- **The parser's state is arrays** (`Parsed.names`, `shapes`, `ops`), with the names also in hash buckets
  (`index`). The runtime's `Std.HashMap` is an association array, so the buckets are written out in `Text.lean`.
- **The emitted code is consed** (`St.rcode`, reversed once by `St.code`; `push_code` is the old equation).
- **The adjoints are an array indexed by value** (`St.tab`, `tabSet`). `tabSet_get` is the law of `upd`, from which
  `setAdj_adj` and `initSt_adj` follow; nothing else in `Correct.lean` had to change. A list of pairs was searched to
  its end for every operand met for the first time.
- **An array is updated in place only when nothing else holds it.** `{ p with names := p.names.push x }` copies,
  because `p` holds the array while it is pushed to: `addOp` and `setAdj` take the structure apart with a `match`
  first, and callers read what they need of the old state before extending it (`toShape`). The same for a string: in
  a `foldl` the text so far is still held by the fold when the function appends to it, so `tableText` is a loop of
  its own (a 96x96 convolution's tables: 1.8 s before, 0.1 s after).

A gdb breakpoint on the copying branch of `arr_unshare`, run over the 285 distinct programs onnxsim's tests send
and grouped by caller, is how the copies were found; none is left that happens once per node. Now: 20000 nodes in
0.3 s, 100000 in 1.5 s, and the output for those 285 programs is byte for byte what it was.
`tests/lean-pathb/autograd/run.sh` bounds a 20000-node graph with broadcasts and skip connections at 20 s.

## Symbolic dimensions (2026-12-23)

A shape may name a size only known when the program runs: `input x N 16`, and products of such (`N*L`, `8*N`).

- **The proof** (`lean/Autograd/Symbolic.lean`). `backward` copies the dimensions it finds and never computes with
  one, so it commutes with any renaming of dimensions: `backward_mapDims`, one `simp` per instruction. A symbolic
  size therefore stands in the shapes as a *code*, a number from `symBase` (10^12) up that means a monomial in the
  sizes, and the compiled `backward` runs on codes unchanged. The shape check is the part that computes; `wfProgS`
  checks the coded program -- equalities of shapes on the codes, "is 1" on the number 1, a reshape's entry count on
  normalized monomials, an index table's axis on a number below the bound -- and `wfProgS_sound` shows it implies
  `wfProg` for every assignment of sizes. `backward_correct_sym` is the result: for every assignment, the gradient
  program built once for the codes is, substituted, the one `backward` builds for that run, and `backward_correct`
  holds for it. No definition of the concrete development changed.
- **The glue** (`Text.lean`). Dimensions are parsed and printed as monomials (`Parsed.syms`, `monos`); the mean's
  `recip:` constant is printed as one (`recip:8*N`); `Expand`, `SumTo` and `Reshape` take symbolic targets. What
  computes with a size refuses a code: a convolution's or a pool's channel and spatial sizes, a kernel, the shape
  under an `Index` table. A symbolic batch under a convolution is fine, since the tables are per sample.
- **Conservative on purpose.** Two different symbols are different sizes, and a symbol is not 1: `N` against `M`,
  or against `5`, does not broadcast. A program that would work when they happen to coincide is refused.

`cases/sym_*.txt` are an MLP, an attention block with an `N*L` reshape and a convolution with a symbolic batch.

## The ONNX slice in, ONNX nodes out (2026-12-23)

The library used to speak a format of its own in both directions, and its caller (onnxsim's `proved_grad.py`) did
the rest: 900 lines turning ONNX nodes into the program, 600 turning the answer into ONNX nodes. A second caller
(C++) would have had to do both again. Both now happen here, in the unproved glue beside the proof:

- **`lean/Autograd/Onnx.lean`** reads the slice as it is -- `tensor` (shapes), `ints` (integer constants), `onnx`
  (nodes with their attributes) -- and makes the program: attributes and their defaults, negative axes, `Reshape`'s 0
  and -1, index tables for slices, pads, gathers, permutations, concatenations and splits (kept axes for a symbolic
  batch), windows over three or more axes as a table and a product, an embedding lookup as a product with a one-hot
  matrix. Tensors it needs in the caller's graph (that one-hot matrix) are nodes the answer starts with.
- **`lean/Autograd/Emit.lean`** writes the answer as `init` / `node` / `grad` lines, for the wanted gradients only,
  inside what a gradient graph is allowed (no `Expand`, `Sign` or `Shape`).

A caller serializes the slice and writes down what comes back: onnxsim's bridge went from 2020 lines to 540.
`cases/onnx_*.txt` are slices as onnxsim's tests send them.

The frontend needed three things for code written with `do` over `Except` in large functions:

- **Instances that reach a lifted lambda as parameters.** An instance bound outside a lambda is hoisted; when the
  lambda is lifted it becomes a parameter, and in the caller it was a constant that is never a value at run time.
  `instParams` (Export.lean) finds, from the call sites, which constant each such parameter is, and the function is
  lowered as if it had bound it. `Except`'s `bind` and `pure` arriving the same way are recognized by their type
  (`isExceptBindType`), as `StateM`'s already were.
- **Equality through an instance nobody can name** goes to `leanrt_beq_via`: a derived `DecidableEq` is a closure
  and is called; one that was a constant has no value, and then numbers and strings are compared as what they are.
  Before, this path called whatever arrived, which for a constant instance was not a closure.
- A lambda shared by two functions (`prNode._lam_0` referenced from `prInit`) is refused; the two were given a named
  helper instead.

## Sizes taken to be equal (2026-12-23)

A slice whose shapes name two sizes that must agree (`[N, 3] + [M, 3]`, a product of `[N, K]` and `[5, 2]`, two
dimensions ONNX left without a name) was refused: the shape check has to hold for every assignment. With a `unify`
line the glue takes them to be equal instead and says so: `Text.lean` marks such a refusal with the two sizes
(`clash`), and `analyzeLoop` (`Emit.lean`) reads one of them as the other from there on and starts again. The answer
begins with `assume A B` lines, and accepting them is the caller's decision -- two sizes that only broadcast because
one is 1 at run time are not equal.

The proof is not touched: it is about the program in which the two sizes have one name, and holds for every
assignment of the names that are left. Covered: broadcasting operands, the inner sizes and batch axes of a matrix
product, a declared shape against the worked-out one, the kept axes of a `Concat`. A symbol gives way to a number,
of two symbols the second to the first; `N` against `2*N`, or one product against another, has no such reading and
stays refused. Cases: `unify_*.txt`, `err_unify_*.txt`.

## Parts of an axis whose size is not known (2026-12-23)

`logits[:, :-1]` with a symbolic length was refused: the gradient of a slice was an index table, which needs numbers.
Two instructions now do without one, `drop` (leave out the first `b` and last `e` places of an axis, `n` are left) and
its adjoint `pad` (zeros in their place). `dot_drop1` is the whole argument, one sum split in three, and it asks
nothing of the sizes. They are used along a symbolic axis only: a slice of a known size still goes through a table, so
no static answer changed.

- **Sizes.** What is left of `L` is written `L-1`, also accepted in a shape. In the shape check a size is another one
  plus and less a number (`Shift`, `moreBy`); of `b`, `n` and `e` one may be such a size (`addsUp`), and
  `backward_correct_sym` holds for the runs in which it is (`ShiftsHold`: `L` is at least 1 for `L-1`).
- **Printing.** A `drop` is an ONNX `Slice`, its bounds counted from the ends that are numbers. A `pad` is a `Pad`
  when both amounts are, else a `Concat` with zeros, whose size is read off a tensor that has it (`symVector`, which
  now also makes `L-3` out of `L`).
- **On top of that:** `x[:, -3:]`, one place (`x[:, 0]`), a `Gather` of several constant places (the stretch they are
  in, then a table), `Concat` with one operand of unknown size, `Split` before a symbolic axis.
- **Names that say nothing.** Shape inference makes a name up for such a size (`unk__0`). A name no input of the slice
  has is read as what the program works out there (`translateOpen`); a name an input has is a claim, and is checked.
- **Still refused:** two unknown sizes along the axis of a `Concat` (a slice back would have no constant bound), steps,
  and windows.

Cases: `sym_next_token`, `sym_first_three`, `sym_last_three`, `sym_pick_first_last`, `sym_gather_some`, `sym_concat`,
`sym_pad_slice`, `sym_made_up_name`, `unify_shifted`, `err_sym_concat_two`.

## Proved arithmetic (2026-12-25)

`lean/Arith` is the second thing onnxsim runs from here (`lean/README.md`): polynomials in symbolic sizes and the range
of an integer accumulator. `lean/ArithMain.lean`'s `Nfcxx.provedCall` is the entry of the library that carries both it
and the autograd: a request that starts with `arith ` goes to the arithmetic, anything else is a program to
differentiate, as before.

- Without GMP the runtime's `Int` was exact in 64 bits and panicked beyond, and `Nat` wrapped. No proof can see that,
  so since the same day the runtime has integers of any size of its own there: the few `mpz` functions it uses, on
  limbs of 32 bits (`leanrt.c`), and one path for both builds. Operands that fit 64 bits, negative ones too, take a
  short way without them. `tests/lean-pathb/bignum/run.sh` holds both builds to Ruby's integers. The conversion of a
  big number to a double is now the nearest one in both; GMP's `mpz_get_d` cuts off.
- Rescaling (`Requant.lean`) needed them: an accumulator times two 24-bit mantissas over a third has about 100 bits.
- Not lowered yet, and worked around in the source: `min` and `max` on `Int` (`Int.instMax`), and an `Int` literal of
  more than 62 bits.
- Passes of a loop, places in memory and chains of views came later the same day (`Loop.lean`, `Plan.lean`,
  `View.lean`). They found two faults here, both fixed: `l[i]?` and `l[i]!` of a `List` were lowered to the helpers of
  an `Array`, whose instance wrapper they share (a wrong element or a crash; now `leanrt_list_get_opt`/`_bang` by the
  `GetElem` instance inside, and any third collection is refused), and `"-9223372036854775808".toInt?` was `none`
  without GMP.
- `f` as a bare function value is not lowered for a primitive such as `Int.toNat`: write `fun j => j.toNat`.

Test: `tests/lean-pathb/arith/run.sh`.

## A proved lowering (2026-12-29)

The proofs under `lean/` are about Lean definitions; what runs is what the exporter, `lean_lower`, the code generator
and the runtime make of them. `lean/ProvedCode` tried the far end (theorems about the emitted instructions) and found
it too costly beyond leaf functions. This is the near end: the step from Lean's compiled code (LCNF) to the dump, where
the `ToString` instance of `IO.println` was lost. It covers a fragment of LCNF, grown in six steps, and nothing else.

**The fragment.** A function, with parameters and a result of any type, whose LCNF uses only:

- numbers: `Nat` literals up to 2^62, `Nat.zero`, `Nat.succ`, `+`, truncated `-`, `*`, `/`, `%` on `Nat` (through
  `instHAdd _ instAddNat` and the like, or `Nat.add` and the like), `Nat.decLt`, `==` on `Nat`, `Bool` and `Char`,
  `decide`;
- constructors: a constructor on all its fields, one without fields (its index), a projection, `Except.pure` and
  `Except.error` (the constructors `ok` and `error`), `Int.ofNat` and a literal of an `Int` (the number);
- `cases` on `Bool` (both arms), on `Nat` (`zero` and `succ`), and on an inductive type with its fields bound, with
  or without a default arm;
- join points and jumps to them;
- calls of functions of the module, on all their arguments (a call), on the first of them (a closure with the
  captured values), with erased arguments; `Except.bind` on both arguments (a call of the exporter's wrapper);
- string literals;
- helpers of the runtime that are functions of values: `++` on strings and on lists, `String.decEq`,
  `String.decLt`, `Nat.decLe`, `Nat.decEq`, `Nat.beq`, `Nat.blt`, `instDecidableEqNat a b`, the `Int` operations
  (`+`, `-`, `*`, `/`, `%`, `Int.neg`, `Int.toNat`, `Int.natAbs`, `<`, `≤`, `=`), `toString` of a `Nat` and of an
  `Int`;
- (fifth step) a variable that is applied: a closure that is called, on any number of arguments; a function of the
  module on more arguments than it takes (a closure of it over the first ones, applied to the rest);
- (fifth step) `==` and `!=` through an instance (`instBEqOfDecidableEq`, `BEq.beq`, `bne`): on strings, `Int` and
  `Nat` the helper, on `Bool` and `Char` the comparison, and through any other instance, which is a value (a closure
  of the module, or a parameter), `leanrt_beq_via`; `!=` is 1 minus the answer; `instDecidableNot` is a comparison
  with 0; `Unit.unit`;
- (fifth step) the `Except` monad dictionary, as the exporter resolves it at export time: a parameter or a variable
  whose type is the dictionary is no value, and `throw`, `pure`, `bind` and `map` through it are the constructors
  `error` and `ok` and calls of the exporter's wrappers `Except.bind` and `Except.map`; a projection of a dictionary
  is the dictionary;
- (fifth step) instances that are erased or are the identity (`instToStringString`, `inferInstanceAs`, `Nat.cast` at
  `instNatCastInt`, `Char.toNat`, `UIntN.toNat`), instances that are closures of the exporter's wrappers
  (`Int.instDecidableEq`, `instToStringNat`, `instHAdd inst` alone), `Char.ofNat` of a literal, and more helpers:
  `String.toNat?`, `String.toInt?`, `String.startsWith`, `String.drop`, `String.length`, `String.data`,
  `String.get`, `String.next`, `String.extract`, `String.intercalate` and the like, `Nat.gcd`, `Nat.pow`, a
  difference of positions;
- (sixth step, 2026-12-30) arrays, as helpers of the runtime that are functions of values: `Array.mkEmpty`,
  `mkArray`, `Array.push`, `Array.pop`, `Array.size`, `Array.get`, `Array.getD`, `Array.get!`, `Array.set`,
  `Array.set!`, `Array.swap`, `Array.toList`, and `a[i]?` and `a[i]!` on an array or a list (through
  `instGetElem?OfGetElemOfDecidable`, which the exporter resolves to `leanrt_array_get_opt`, `leanrt_list_get_opt`
  and the `_bang` ones); `String.push`;
- (sixth step) `UInt8`, `UInt16` and `UInt32`: a literal and `ofNat` (the helper that takes the remainder), `<`, `≤`
  and `=` on two of them; `=` and `<` on two characters as a value; the bit operations on `Nat` (`<<<`, `>>>`,
  `&&&`, `|||`, `^^^`); `<|>` on `Option` (a call of the exporter's wrapper).

A callee need not be in the fragment. Not in it, and written by the exporter as before: `IO`, `forIn` on a list or
an array, `Array.any` and the other array functions that take a closure, the `StateT` dictionaries, `Int.negSucc`
and `cases` on `Int`, a constructor with erased fields, a `cases` whose default is dead, a literal past 2^62,
`unreachable`, `panic`.

**What is in `lean/PathBProved`** (a library of its own, no meta code, core Lean only):

- `IR.lean`: the dump for the fragment as data (`IR.Op`: `const`, the two-operand operations, `call`, `pap`, `ctor`,
  `proj`, `ctag`, `str`, `extern`, `apply`, the `switch` forms, `return`, a join point, a jump), the text it is written as
  (`IR.Fun.text`, line for line what `Export.lean` writes), and what it means (`IR.Ops.exec`, `IR.Prog.run`). A value
  (`Val`) is a tree: a natural number of any size, a constructor with its fields, a closure, a string, an array (the
  list of its elements) or a negative `Int` (the last two since the sixth step). A slot holds
  a value or nothing; reading nothing is stuck, an arm that does not return is stuck, a field a value does not have
  is stuck. This meaning is a definition. It says what everything after the dump is trusted to do.
- `Src.lean`: LCNF for the fragment as data (`Src.LetVal`, `Src.Code`) and what it means (`Src.Code.eval`,
  `Src.Prog.run`).
- `Compile.lean`: `compileCode`, `compileFun`, `compileProg`. A plain function, with the exporter's slot numbering.
- `Correct.lean`: the proofs.
- `Enc.lean` (sixth step): `Enc α`, how a Lean value of type `α` is a value of the dump (`enc`, `dec`,
  `dec (enc a) = a`), with instances for `Nat`, `Bool`, `String`, `Int`, `Unit`, `Option`, `Prod`, `Except`, `List`
  and `Array`; and `Helpers prim`, one field a helper, what the runtime is trusted to compute (below).

**The theorems.** Two things are parameters, and everything holds for every one of them: `ext`, what the functions
outside the fragment return, and `prim`, what a helper of the runtime computes from the values it is given.

```lean
theorem compileFun_correct (ext : Ext) (prim : Prim) {f : Src.Fun} {g : IR.Fun}
    (h : compileFun f = some g) (args : List (Option Val)) : g.run ext prim args = f.run ext prim args

theorem compileProg_correct (ext : Ext) (prim : Prim) {sp : Src.Prog} {ip : IR.Prog}
    (h : Compiled sp ip) : ∀ (fuel i : Nat) (args : List (Option Val)),
      IR.Prog.run ext prim ip fuel i args = Src.Prog.run ext prim sp fuel i args
```

`Ext` is `Nat → List (Option Val) → Option Val` and `Prim` is `String → List Val → Option Val`; an argument that is
`none` is an erased one. `Compiled sp ip` says `ip` holds `compileFun` of each function of `sp` at its index; `fuel`
bounds how deep calls nest. Equality is of `Option Val`: the same value, or both stuck.
`#print axioms compileProg_correct`: `propext`, `Classical.choice`, `Quot.sound`. No `sorry`.

Under them is `compileCode_ok`, by one induction over the code: for a body, its operations run to what the body
evaluates to when the slots hold the variables in scope (`Inv`) and the labels in scope go on as the join points do
(`JInv`); for the arms of a `cases`, the arm of the constructor index, or the default, gives what the arms evaluate
to. What the proof is about is small and is where this lowering can go wrong: which slot a variable gets, that a
later slot never overwrites a live one, aliases (`instOfNatNat x` and `decide` share the slot of `x`), the extra
slots of `Nat.succ` and of the `succ` arm, the slots of the fields of an arm and the slot of the constructor index
after all the arms, which arm of a `switch` runs, the argument slots of a call, and at a jump that the copies into
the parameter slots, done one after the other, are the same as done at once (`okCopies`: the proved function gives
the function up when it cannot see that, and the exporter's text is then written).

**What a closure does** (fifth step). `apply` needs a meaning for a closure that gets arguments, and that is a call
into the module. It is a definition in `IR.lean`, shared by the two sides, and follows `leanrt_apply_own`:

```lean
def Val.apply (call : Nat → List (Option Val) → Option Val) : Nat → Val → List (Option Val) → Option Val
  | fuel + 1, .clo f arity caps, args =>
    if caps.length + args.length < arity then some (.clo f arity (caps ++ args))
    else
      match call f (caps ++ args.take (arity - caps.length)) with
      | some v =>
        if caps.length + args.length = arity then some v
        else Val.apply call fuel v (args.drop (arity - caps.length))
      | none => none
  | _, _, _ => none
```

Too few arguments give a longer closure; enough of them call the function (`call` is the module one level of `fuel`
down, as for a `call`), and what is left over is applied to the result. Its own fuel is the number of arguments plus
one. Applying something that is not a closure is stuck. `Val.beqVia` is `==` through an instance that is a value: a
closure is applied to the two operands, anything else goes to `prim "leanrt_beq_via"`, as the helper of the runtime
does.

The statements of `compileFun_correct` and `compileProg_correct` did not change with this step. What changed is
what they are about: `Src.LetVal` has six more forms (`apply`, `beqVia`, `unit`, `isZero`, `neg`, `over`), `IR.Op`
three more (`apply`, `beqVia`, `unit`), and both meanings use `Val.apply` and `Val.beqVia`. Because the same
definition stands on both sides, the theorem says the lowering keeps the meaning of an application, not that
`Val.apply` is what `leanrt_apply_own` does; that is trusted (below).

**What the meaning leaves out, on purpose.** The dump has no reference counts; `lean_lower` adds them, and the
runtime updates a string or an array in place when the count is one. `IR.Ops.exec` knows no counts and no places: a
helper is a function of values (`prim`). So that an update in place is never seen by another holder of the value is
not proved here; it is part of what `lean_lower` and the runtime are trusted for. Nothing here models
`reset`/`reuse`: the route does not emit them.

**Arrays (sixth step): what the model says and what it trusts.** An array is `Val.arr elems`, a list of values,
and an array helper is a function of such lists like any other helper: `leanrt_array_push` of `arr l` and `x` is
`arr (l ++ [x])`, `leanrt_array_set` of `arr l`, `i` and `x` is `arr (l.set i x)`, `leanrt_array_size` is the
length, and so on (`Helpers.arrPush` ... in `Enc.lean`). The model has no place where an array lives, so in it
`a.push x` leaves `a` as it was. The runtime writes into `a` when its count is one. Stated plainly, the model
trusts:

- that the update in place is not observable: the runtime writes into an array (or a string, for `String.push`
  and `++`) only when no one else holds it, and the counts `lean_lower` adds are right, so a holder that reads the
  array later sees the old elements. This is the reference-count discipline. It was already trusted for every
  function outside the fragment, which is where all the array code was; the sixth step moves the array functions
  under the same trust, it does not add a proof of it. `Ax.pushLen` in the fixture (`(a.push x).size + a.size`) is
  the case where it matters, and the differential suites run such programs against Lean;
- that each helper computes what its field of `Helpers` says, for arrays of every size (the fields are read off
  `leanrt.c`, they are not proved against it);
- that `leanrt_array_get_bang` and `leanrt_array_set` out of range give the default and the array unchanged. They
  also write Lean's panic message to stderr; the model is of the value alone;
- that a `UInt32` is its number below 2^32 (`leanrt_u32_ofnat` is the remainder); arithmetic on it is not in the
  fragment, only literals, `ofNat` and comparisons.

`compileProg_correct` did not change: `Val` has two more constructors (`arr`, `negSucc`), which no operation of
the lowering looks into, and the proofs got the two cases where they split on a value. A negative `Int` is
`Val.negSucc n`; it is there for `Enc Int` (what the `Int` helpers return), the lowering still refuses
`Int.negSucc` and `cases` on `Int`.

**How the exporter uses it** (`lean/LeanPathB/Proved.lean`, not proved). For every function it writes,
`exportLeanPathB` calls `Proved.viaProved`: `reifyDecl` reads the LCNF declaration into a `Src.Fun` or says why it is
outside the fragment. Inside, the text written to the dump is `(compileFun src).text`, and the exporter's own text for
the function must be the same string; if not, the export fails with both texts (two lowerings disagree, one is wrong).
Outside, the exporter's text is written as before. So the dump of an existing program does not change, and
`LEANPATHB_PROVED=off` gives the same bytes. `LEANPATHB_PROVED_REPORT=FILE` lists, a function a line, `proved` or `own`
and why.

No disagreement was found, in the four exports below or in the test suites: every function the proved lowering takes
gets the text the exporter wrote for it.

Functions written by the proved lowering, of all the functions of the export:

| export | Nat/Bool only | + constructors, `cases` | + strings, helpers | + join points | + closures called, instances, `Except` | + arrays, `UInt32`, bit operations |
| --- | --- | --- | --- | --- | --- | --- |
| the checker (`lean/Main.lean`, `main`) | 7 / 580 | 271 / 580 | 324 / 580 | 333 / 580 | 524 / 580 (488) | 516 / 580 |
| `lean/Arith` (`Nfcxx.Arith.run`) | 3 / 300 | 112 / 300 | 215 / 300 | 244 / 300 | 283 / 300 | 298 / 300 |
| `lean/Autograd` (`differentiateText`) | 6 / 671 | 216 / 671 | 353 / 671 | 391 / 671 | 606 / 671 | 670 / 671 |
| `lean/Vision` (`Nfcxx.Vision.answer`) | 11 / 194 | 82 / 194 | 125 / 194 | 135 / 194 | 183 / 194 | 194 / 194 |

(488: after the fifth step was counted, a function that is an `IO` action became a refusal of its own, "an IO
action", 60 functions of the checker, and the count of the checker fell to 488. The sixth step started from 1560
of 1745 and ends at 1678.)

Why the rest are refused after the sixth step (67 functions of 1745): an `IO` action 60 (all in the checker); a
position plus a character 2; and one each of `unreachable` (`List.get`), `panicCore`, `forIn` on a list, `forIn`
on an array, `Array.any`. No disagreement with the exporter's text was met in the four exports with the new forms.

Why the rest were refused after the fifth step (the first reason met in each function, the four exports together,
149 functions of 1745): the array functions, 112 (`Array.getD` 28, `Array.mkEmpty` 25, `Array.size` 20,
`Array.toList` 14, `Array.push` 12, `forIn` on an array 9, `Array.mkArray` 2, `Array.get` 2); `UInt32` (`instOfNat`
5, `ofNatCore` 2, `decLe` 1); `IO` (`eprintln` 4, `FS.readFile` 3, `println` 2); `instGetElem?OfGetElemOfDecidable`
5; `instDecidableEqChar` as a value 4; `forIn` on a list 3; a position plus a character 2; `String.push` 2 (it
updates in place); and one each of `unreachable`, `panicCore`, `instHOrElseOfOrElse`, `instHAndOfAndOp`.

Before the fifth step (the fourth column, 642 functions): `==`
through an instance (`instBEqOfDecidableEq`, 100), a variable that is applied (87), `Except.instMonad` (70), a
projection of a monad dictionary (55), `instToStringString` (25), `instNatCastInt` (25), the array functions
(`Array.mkEmpty` 23, `Array.getD` 23, `Array.size` 15, `Array.push` 12, `Array.toList` 11), `String.toNat?` (20),
`List.foldl` (13), `String.startsWith` (12), and a tail of string and `Int` functions. Before the steps were chosen
the dumps were counted by the operations each function uses: constructors alone opened about a third of the
functions, the helpers and strings most of the rest, join points little by themselves but a tenth once the others
were in.

**From the Lean definition to the dump, for a function** (`tests/lean-pathb/proved/Proved.lean`).
`pathb_proved_prog ENTRY as NAME` (`LeanPathB/ProvedCmd.lean`) runs the export and defines `NAME` as the list of the
`Src.Fun`s that were written by the proved lowering, with their indices. The fixture then proves, by hand, for nineteen
functions (numbers and Booleans, a structure, `Option`, `List`, two recursions over a list, a join point, a string),
first that `NAME` evaluates to the Lean definition and then, by `compileProg_correct`, that the lowered module does:

```lean
theorem fact_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 18 [some (.nat n)] = some (.nat (fact n))
theorem sumList_emitted (l : List Nat) (fuel : Nat) (h : l.length < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 6 [some (encList l)] = some (.nat (sumList l))
theorem greet_emitted (hp : Helpers prim) (s : String) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 4 [some (.str s)] = some (.str (greet s))
theorem entry_emitted (hp : Helpers prim) (fuel : Nat) (h : 11 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 0 [] = some (.nat entry)
```

Same three axioms. `encList`, `encOpt` and `encPt` say how a Lean value is a value of the dump (a structure is
constructor 0 with its fields, `[]` and `none` are 0, `x :: xs` and `some v` are constructor 1); they are definitions
of the fixture. `Helpers prim` states what three helpers compute (`≤` on numbers, `++` and `=` on strings) and is a
hypothesis: the runtime is trusted to meet it. These are statements about the Lean definition (the kernel's `fact`),
so for these functions neither Lean's compilation to LCNF nor `reifyDecl` is trusted: a wrong reading would make the
first half unprovable. The proofs are by hand (`simp` with the evaluators, a case split where the definition has
one, an induction for a recursive function); a statement needs the encoding of each argument and
result type and, for a function that calls others, their theorems first (for what a command writes by itself, see
below).

`tests/lean-pathb/proved/Wider.lean` does the same for the fifth step. A closure is a value of the dump, not a Lean
function, so a theorem about a function that takes one has a hypothesis about that value: what applying it gives,
at every depth of calls from `c` on.

```lean
def ClosesEmitted (fv : Val) (f : Nat → Nat) (c : Nat) : Prop :=
  ∀ fuel, c ≤ fuel → ∀ n,
    Val.apply (IR.Prog.run ext prim (compileProg prog) fuel) 2 fv [some (.nat n)] = some (.nat (f n))
theorem sumWith_emitted (f : Nat → Nat) (fv : Val) (c : Nat) (hf : ClosesEmitted ext prim fv f c) (l : List Nat)
    (fuel : Nat) (h : c + l.length < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 12 [some fv, some (encList l)] = some (.nat (sumWith f l))
theorem addK_closes_emitted (k : Nat) : ClosesEmitted ext prim (.clo 13 2 [some (.nat k)]) (addK k) 1
theorem samePt_emitted (hp : Helpers prim) (p q : Pt) (fuel : Nat) (h : 2 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 11 [some (encPt p), some (encPt q)] = some (.nat (samePt p q).toNat)
theorem safeDiv_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 6 [some (.nat a), some (.nat b)] = some (encExcept (safeDiv a b))
```

Twelve theorems: a closure called twice and in a recursion over a list, the closure a caller makes meeting the
hypothesis, `==` on a structure through its `DecidableEq` instance given as a closure, `!=` on strings, `¬`, `throw`
and `pure` of `Except`, `()` given to a closure, two helpers on strings, and an entry that uses them all and an
instance without parameters applied to two arguments. A function that uses `bind` of `Except` is written by the
proved lowering too, but its theorem would need the exporter's wrapper `Except.bind`, which is outside the
fragment, as an assumption on `ext`; run.sh only checks that such functions are taken and the program runs.

**The theorem written by a command.** `pathb_proved_theorem FN in PROG as NAME` (`LeanPathB/ProvedCmd.lean`)
states and proves

```lean
theorem NAME (ext) (prim) [(hp : Helpers prim)] (x1 : T1) ... (fuel : Nat) (h : K < fuel) :
    IR.Prog.run ext prim (compileProg PROG) fuel INDEX [some (enc x1), ...] = some (enc (FN x1 ...))
```

`enc` is `Enc.enc` (`.nat x` for a `Nat`, `.nat b.toNat` for a `Bool`, `.str s` for a string are written out).
`hp` is there when the function, or one it calls, uses a helper. `K` is how deep the calls nest. It was widened on
2026-12-30 from "arguments and result `Nat` or `Bool`, no call, no helper, no constructor". Its class now:

- argument and result types with an `Enc` instance: the ones of `Enc.lean`, and any structure or inductive type
  without parameters that is not recursive and whose fields have one: the command derives the instance and its
  `simp` rules the first time the type is met (a constructor without fields is its index, a structure with one
  field is the field, as the exporter writes them);
- a body with constructors, projections, `cases`, join points, strings, the helpers that have a field in `Helpers`
  (numbers, strings, lists, `Int`, arrays);
- calls of functions of `PROG` that already have a theorem from the command: the theorem is used as a rewrite rule
  (stated for every value `v` with `enc (dec v) = v`, so that it matches what the caller built), and `K` is one
  more than the callee's; calls of a function that calls nothing, without a theorem, are run in place;
- a function that calls itself: by induction on an argument that is a `Nat` or a `List`, each tried in turn, with
  the other arguments general; the bound is `K + x` or `K + x.length`. Such a theorem is an end: a function that
  calls it is refused, because its own bound would have to depend on the argument.

Refused by name, before a proof is tried: a type that is dependent or has no encoding (a function, a recursive
type, a type with parameters that is not one of the instances, `UInt32`, `Char`, `Float`); a body with `apply` or
`==` through an instance that is a value (closures: `Wider.lean` does those by hand, with `ClosesEmitted`); a call
of a function the proved lowering did not write, of one without a theorem that calls others, or of one whose
theorem is by induction; a function that is not in `PROG` (not written by the proved lowering, or inlined). The
texts are in `tests/lean-pathb/proved/Arrays.lean` under `#guard_msgs`, five of them.

The proof is one script (`pathb_auto`): the correctness theorem; `simp` with the evaluators, the `Enc` rules, the
callees' theorems and the Lean definition; then, as long as the goal is open, a case split on a condition of an
`if` or on what a `match` of the goal is stuck on, and `simp` again; `omega` at the leaves. A function of the class
can still fail (a `match` the script does not get through, arithmetic `omega` does not decide, a recursion that is
not structural on one argument); then the command fails with the goal, nothing is left behind, and a theorem that
would rest on anything but Lean's three axioms is not kept.

`pathb_proved_theorems PROG` runs it on every function of `PROG` that is a Lean definition, callees first, as
`FN.emitted`, and prints a line for each: `theorem I FN` or `none I FN: why`.

How far it gets. The fixtures: all 18 it is asked for in `Arrays.lean` (arrays with every helper above, `Int`, a
structure, an inductive type, `Option`, two calls deep, a recursion over a list), the eleven of `Proved.lean` and
`Wider.lean` it did before. Run over a whole fixture: 18 of the 20 definitions of `Proved.lean` (not the entry,
which calls a recursion), 18 of 26 of `Arrays.lean`, 8 of 17 of `Wider.lean` (the rest take or make closures). The
four exports
(`pathb_proved_theorems` on the whole export, a few minutes each):

| export | functions the proved lowering wrote | of them Lean definitions | with a theorem |
| --- | --- | --- | --- |
| the checker | 516 | 212 | 38 |
| `lean/Arith` | 298 | 252 | 86 |
| `lean/Autograd` | 670 | 416 | 77 |
| `lean/Vision` | 194 | 134 | 28 |

229 of 1014 definitions. The functions that are not definitions are ones the compiler made (specializations,
lambdas, `_redArg`: there is no Lean definition to state the theorem about). Why a definition has no theorem, the
four exports together: a call of a function without a theorem, 408 (at the root are `List.range`, `List.reverse`,
`List.mapTR`, `String.splitOn` and other recursions of the library, closures, and the reasons below); a type that
is dependent, 102 (polymorphic library functions); a recursive type, 100 (91 in the checker: its trees); a
function type as an argument, about 40; a type without an instance, 36; a call of a function whose theorem is by
induction, 35; the script failing, 41 (most are recursions that are not structural on one argument). So the
command reaches the leaves and the first layers above them, and stops at recursion in a callee and at closures.
These theorems are not part of a build: nothing checks them but running the command, which takes 3 to 12 minutes
an export.

`tests/lean-pathb/proved/run.sh` checks the rest, for the three files: the dump `scripts/lean-pathb-run.sh` writes holds, at each index,
exactly `(compileFun f).text`; the exporter reports each function as `proved`; the program prints what Lean evaluates
the entry to; `off` gives the same dump; and a function outside the fragment is still written and called.

One thing that check found: what `Lean.Compiler.LCNF.compile` gives for a definition depends on what was compiled
before in the same process. A second export of the same entry in one file inlines a callee the first one called. So a
theorem is about one dump, and the comparison of texts is what ties it to the dump that is built.

**What is still trusted.**

- For a function without such a theorem (every one outside the fixture): that the LCNF of Lean's compiler means what
  the kernel term means, and that `reifyDecl` reads it right: that `instHAdd _ instAddNat a b` is `a + b`, that a
  `Bool` and a `Decidable` are 0 or 1, that `decide` and `instOfNatNat` are the identity, which helper a function
  is, that an erased argument is never read. Since the fifth step it also mirrors what the exporter resolves at
  export time: which constants are instances and what each becomes (erased, an alias, a closure of a wrapper, a
  helper), which parameters and variables are `Except` dictionaries and are therefore no values, the table of
  instance parameters of the callees. About 690 lines. The comparison with the exporter's text checks that the two
  read a declaration the same way, not that either reads it right; while the mirror was written it is what showed
  where it was wrong (a difference of positions, which the exporter writes as a subtraction).
- `Val.apply` and `Val.beqVia`: that `leanrt_apply_own` and `leanrt_beq_via` do what these say, for a closure with
  too few, enough and too many arguments, and that a closure never holds more arguments than its function takes.
  That a closure given to a function is one for the Lean function meant is a hypothesis of each theorem
  (`ClosesEmitted`), proved where the closure is made in the fragment.
- The exporter's wrappers (`Except.bind`, `Except.map`, the closures of instances such as `instToStringNat`): they
  are functions of the dump outside the fragment, so `ext`.
- `IR.Fun.text`, and that `lean_lower.cpp` reads that text as the `IR.Op`s it was printed from. There is no proved
  parser.
- That `lean_lower.cpp`, `scripts/pathb-qbe-emit.rb` or the C emitter, the code generator or C compiler, and
  `leanrt.c` implement `IR.Ops.exec`: among them that `add`, `sub`, `mul`, `div`, `mod` are Lean's `Nat` operations
  at every size (the unboxed entry, its bail-out to the boxed one on overflow, the runtime's and GMP's big numbers),
  that a constructor without fields is its index and `ctag` reads either, that a call passes its arguments to slots
  0, 1, ... of the callee, the reference counts `lean_lower` adds and the updates in place they allow, and the tier.
- `prim`: what each helper computes. A theorem about a function that uses one has it as a hypothesis, since the
  sixth step the one structure `PathBProved.Helpers prim` (61 fields, read off `leanrt.c`); for the array helpers
  that includes that an update in place is not observable (above).
- The `(unboxed)` mark has no meaning in `IR.lean`; `reifyDecl` computes it as the exporter does, and that it is a
  safe hint is `lean_lower.cpp`'s business.
- `ext`: a callee outside the fragment is taken to be a function of its arguments.
- Termination and resources. `IR.Prog.run` with enough `fuel` is the claim; that the machine's stack is deep enough
  is not.

**Next.** What the lowering still refuses is `IO` (an effect, which the meaning does not have; 60 of the 67
functions left) and `forIn`. That an update in place is not observable is trusted, not proved: a meaning with
places, or a proof on the `lean_lower` side, is not started. The generated theorem stops at a callee whose theorem
is by induction (a meaning without fuel, or a fuel that only has to be large enough, would lift that), at
closures, and at recursive and polymorphic types (an `Enc` instance by structural recursion, and a statement for
every instance of a type parameter). A proved reader of the dump on the C++ side is separate work.

**Under Lean 4.37.1 (2026-12-31).** What changed for this section when `lean/` moved from 4.14.0, and what
`tests/lean-pathb/proved` now holds (the indices and statements quoted above are those of 4.14):

- The compiler returns the declarations of a batch in an order of its own (it looks like by size), so the indices
  of the functions in a dump changed; the fixtures name the new ones.
- A `cases` on a `Bool` comes with its arms in either order, or with one of them as a `default`. The slots are
  numbered in the order the arms are lowered, and `compileCode` fixes that order as `false`, `true`: the exporter
  now brings every such `cases` to that form first (`boolCasesCode` in `Export.lean`), which changes slot numbers
  in a dump and nothing else.
- A `match` on a `Nat` (`0`, `n + 1`) is compiled to `Nat.decEq x 0`, a `cases` on the `Bool` and `Nat.sub x 1`;
  `cases` on `Nat` with `zero` and `succ` is no longer met. `Nat.decEq` is the helper `leanrt_nat_deceq`, so the
  theorems of `fact`, `sumTo` and `upTo` in `Proved.lean` have the hypothesis `Helpers prim` (its field `natEq`),
  which they did not have.
- `decide (a = b)` on strings is `String.decEq` in place (the wrapper `instDecidableEqString` is not in the dump of
  `Proved.lean`: 19 functions, not 20). The `BEq String` instance comes inlined out of
  `String.instLinearOrderPackage` as `instBEqOfDecidableEq._redArg._lam_0 inst`; the exporter reads that name as
  `instBEqOfDecidableEq` (`aliasOf`), so `==` and `!=` on strings are the helper as before, not two closure calls.
- `a[i]?` and `a[i]!` on an array are inlined to `Array.size`, `<` and `Array.getInternal`, and to
  `Array.get!Internal`: the five library functions the dump of `Arrays.lean` had for them are gone (26 functions,
  not 31). The generated theorem of `opt` uses `Helpers.arr_get`, a consequence of the field `arrGet` for an index
  in range.
- `String.startsWith` is generic over a pattern and is compiled to code over `String.Slice`; what it was on two
  strings is `String.Internal.isPrefixOf p s`, a function of Lean's runtime without a definition. The reifier
  reads that as `leanrt_string_startswith`; `Wider.lean` uses it, and states what the helper computes in terms of
  it in its own hypotheses. `Helpers.strStartsWith` in `Enc.lean` still speaks of `a.startsWith b`, so
  `pathb_proved_theorem` proves nothing about a function that uses `isPrefixOf`.
- In `Wider.lean`, `konst` and `useMix` are functions of the dump (they were inlined into the entry), and `eqVia`
  is called with the instance as an argument (it was specialized): 22 functions, not 19.

## Where a call into the libraries spends its instructions (2026-12-29)

The exporter had been found to emit `String.Pos` arithmetic as a closure built and applied per character (fixed for
`instHSubPos` and `instHAddPosChar`, 35-38% of a call into `lean/Arith`). The dumps of the other two libraries were
then scanned for the same shape, a `pap` whose only use is an `apply` in the same function, and real requests were
profiled (`valgrind --tool=callgrind`: the cases of `tests/lean-pathb/autograd/cases` and the requests of
`tests/lean-pathb/vision/cases.txt`, each 20 times through `leanrt_call_string_here`).

- **No more of that shape.** The autograd dump has none; the vision dump has two (`instHAddPos` in `Substring.next`
  and `Substring.take`), which the requests hardly run. `leanrt_apply_own` is 1.8% of the autograd run and 0.8% of
  the vision run, most of it functions that are passed on (`List.map`, `foldl`). The exporter was left as it was.
- **Vision: `Int` arithmetic.** 65% of the run was `int_binop`, `small_int`, `set_int` and `int_cmp`: the check of
  a quantized kernel (`Arith.Requant.ulp`, `rnd`) does a few hundred million operations on small non-negative
  `Int`s, and each went through the general path (about 60 instructions for a sum). `leanrt_int_add`, `sub`, `mul`,
  `lt`, `le`, `eq`, `ediv` and `emod` now start with the case of two scalar words. A scalar is a value from 0 to
  2^63-1 (a negative `Int` is always a bignum), so the result is taken directly when it is such a value again, and
  is the word the general path gives; everything else goes there as before. `leanrt_nat_pow` does its squarings in
  64 bits instead of 128 (the bound tests are the same; `__divti3` was 2% of the run). 29.35 to 11.47 billion
  instructions (-61%), with the same answers.
- **Text.** `leanrt_string_get` and `leanrt_string_next` take an ASCII byte without `utf8_len_at` (it is its own
  character and always a boundary). With the `Int` paths: autograd 2.575 to 2.548 billion (-1%), 100,000 varied
  calls into `lean/Arith` 8.08 to 7.45 billion (-8%), 100,000 repeated ones 5.06 to 4.68 billion (-7%).
- **Autograd: the name tables**, about 60% of a call on the test cases. See the next section.

Fixture: `runIntEdges` in `tests/lean-pathb/proofs` (every pair of values at and beside 2^63, of both signs, through
the eight `Int` operations; powers that just fit a word and just do not; `String.get`/`next` over characters of 1 to
4 bytes), with the value Lean's `#eval` gives.

### Tables of 4096 buckets (2026-12-29)

`lean/Autograd` keeps its names in arrays of `nameBuckets` = 4096 lists. On the test cases (slices of one node, as
onnxsim sends them) a request spent about 60% of its instructions making, copying and freeing such arrays. Three
causes in the route, one in the source; 20 rounds over the 57 cases, same answers at every step, peak memory 71 MB
throughout:

| step | instructions | copies of a table (57 cases) |
| --- | --- | --- |
| before | 2.548 billion | 429 |
| `mkArray` in one allocation | 1.605 billion | 429 |
| projections brought together | 1.436 billion | 286 |
| a set per function (`lean/Autograd/Onnx.lean`) | 1.274 billion | 148 |
| `List.foldl` hands its accumulator over | 1.160 billion | 60 |

- **`mkArray n v`** was not lowered, so the library built an empty table by 4096 pushes (`emptyIndex`, `emptyTens`,
  `emptyNames`). It is `leanrt_array_mk` now: one allocation, the slots share `v`. A table made once per process
  would not help: the first write to a shared array copies it, and a copy costs what making one does.
- **Projections are brought together** (`hoistProjs` in Export.lean, on every declaration; `LEAN_PATHB_NOHOIST=1`
  turns it off). The LCNF passes leave each projection where its value is first needed, so
  `{ p with ox := { p.ox with tens := p.ox.tens.set! h v } }` read `p.ox` and `tens`, updated the array, and only
  then read the other fields of `p.ox` and `p`: both were alive at the update and held the array, which was copied
  on every `tensor` line however exclusive `p` was. Lean's own code generator does not have this (its
  `struct_cases_on` pass takes the structure apart first). With all projections of a structure at the first one, the
  structure is dead after them and gives its fields up when exclusive (the deferred projection counts), and the
  update is in place.
- **`List.foldl` with a function value** (`__wrap_List.foldl`) was a `loop` in the dump. A body with a loop is
  released the old way, without liveness, so the accumulator was passed to the closure with a count of its own and
  released after the call: a function that updates an array it is folded over copied it at every step. The wrapper
  is now a call of itself in tail position, in a `switch` whose arms all end, which the lowering turns into a jump
  with liveness; the accumulator moves into the `apply`. The wrappers that are still loops
  (`__wrap_List.forIn_Except`, the `mapM` and `forIn` ones) pass their state the same old way.
- **In the source:** `translateAll` wrote `mkArray nameBuckets []` for three sets, the compiler made them one value,
  and each use began with a copy; one of the sets answered a single question. Two sets are now each made in a
  function of its own that is not inlined (`madeNames`, `inputNames`), and the question is asked of the two lists.
  This is the glue (no theorem is about it); `#print axioms` of `backward_correct`, `backward_correct_sym` and
  `bwd_eq_bwdTR` is unchanged.
- **Left:** about one copy a request, all where the source holds two states that share a table: `translateOpen`
  runs the slice's state `p` and the program's state `q` side by side, starts them as the same value
  (`translateOpen known p p`), and gives `q` the tables of `p` at each node (`{ q with ox := p1.ox, .. }`), so
  `setTens` (in `learnShapes`) and `indexName` (in `addInputs`) write to arrays that the other state still holds.
  That is a copy of a shared value on its first write. What remains of the tables is 15% of a call (`free_obj` of
  them 8%, `arr_unshare` 4%, `leanrt_array_mk` 3%): a request still makes three tables of 4096 for a slice of a
  few names.

On the other libraries the grouping of projections changes little: the vision requests 11.473 to 11.505 billion
(+0.3%), the arithmetic the same to four digits.

Fixture: `runTables` in `tests/lean-pathb/proofs`.

`scripts/lean-pathb-run.sh` keeps `lean_lower` and the runtime's objects between runs. They were keyed by
modification time, in a directory all checkouts share, so a run could link the runtime of another worktree if that
object was the newer file. The names now carry a hash of the sources, their headers, the flags and the compiler.

### Lambdas of the first export (2026-12-29)

`++` and `+` inside the lambdas of a `do` block, or of any function that also calls a generic definition of its own
module, were refused ("non-String/List HAppend", "an instance that is not a known constant"). The instance was not
the cause. A generic definition makes the exporter run twice (`attempt` 1: once the definition has been compiled, the
compiler specializes its callers). The second run compiles the entry again and gets new lifted lambdas; the cache
then hands back those of the first run with their parent, since the compiler sometimes reuses a lambda without
returning it again. Nothing refers to the old ones any more, so no call site names the instances they take as
parameters (`instParams` had nothing to ask), and they were refused: code that never runs. A lifted lambda that
nothing refers to is now left out before emission. Other declarations are kept whether referred to or not, because
the emission looks some of them up by name.

`instParams` itself is now a fixed point with three states for a parameter (nothing known yet, one constant, not a
constant) instead of six rounds over two. A parameter that some reference gives a run-time value, or leaves open in a
partial application, is not a constant even if every other reference passes the same instance (before, such a
reference was not counted); one that stops being a constant takes those it is passed on to with it; and the
parameters of the entries are unknown. The dumps of `lean/Arith`, `lean/Autograd` and `lean/Vision` are the same
under the new rule, byte for byte (before the dead lambdas are dropped, which removes two from the arithmetic).

Fixtures: `runLamAppend` in `tests/lean-pathb/proofs`; `tests/lean-pathb/diff/Show.lean` builds its strings in the
`do` block of `main` too.

`repr` was still refused at this point; the next section lowers it.

## `repr`: Lean's own `Std.Format` (2026-12-29)

`repr x` is lowered: the exporter takes Lean's `Repr` instances, `Std.Format` and its pretty printer
(`Std.Format.pretty`, `prettyM`, `be`, `spaceUptoLine`) like any other code of the library. Nothing of it is
written again in C, so the text, the escapes of `Char` and `String`, and the places where a line is broken (width
120, or the width given to `Format.pretty`) are Lean's. Six things stood in the way, none of them about `Format`:

- **`modify f` applied to the state at once.** `pushOutput s := modify fun ⟨out, col⟩ => ..` is lifted to a function
  that takes the state as its last parameter, so `modify` has three arguments there (instance, function, state)
  where the exporter knew two (the action as a value). With the state it is a call of the same wrapper
  (`__wrap_StateT.modify`) instead of a closure of it. This was the "malformed modify application".
- **A `Monad` dictionary read by a callee.** `Std.Format.be` is generic (`[Monad m] [MonadPrettyFormat m]`) and
  the compiler does not specialize it for `pretty`: it gets both dictionaries as values and projects `bind` and
  `pure` out of the first. The exporter keeps no value for `StateT.instMonad`: where the monad is known, binds are
  lowered directly, and the slot of the instance is never written. So the callee projected out of a dummy, and the
  program stopped with "projection of a non-constructor". Now `callArg` looks at the callee's parameter: if its
  type names `StateT`/`StateM`, the callee tracks it the same way and gets the dummy as before; if it does not (a
  monad variable), the dictionary is built by `__dict.StateT.instMonad`, a function of the dump that returns the
  structure in the shape the compiler gives it (`Monad` = (toApplicative, toBind), `Applicative` = (toFunctor,
  toPure, toSeq, toSeqLeft, toSeqRight), `Functor` = (map, mapConst); a class with one method is that method).
  Its seven functions are `StateT.map`, `StateT.pure`, `StateT.bind` over `Id` and the defaults of `Applicative`,
  written in the dump like the wrappers `__wrap_StateT.bind` and `__wrap_StateT.pure` that were there. The
  `Applicative`, `Functor`, `bind` or `pure` of such a monad, passed on to a generic callee, are fields of the same
  structure. The `MonadPrettyFormat` dictionary needed nothing: it is an ordinary structure of closures.
  Functions that know their monad are emitted as before: the dumps of `lean/Arith`, `lean/Autograd` and
  `lean/Vision` differ only in the indices of the wrappers that follow the eight new functions.
- **`++` at an instance that is a value.** `Append` has one method, so an instance is its `append` function:
  `a ++ b` at `Std.Format.instAppend`, at an instance of the program or at an instance parameter is an `apply` of
  that value, and `++` as a function is the value itself. String and List keep their helpers.
- **`==` and `!=` on `String.Pos`** (`p != s.endPos` in `spaceUptoLine`): `instDecidableEqPos` is the Nat equality
  of the byte indices.
- **A callee with a unit constant inlined into an `(unboxed)` function** (`lean_lower`): the raw twin of an
  unboxed function has no form for a constant that is not a Nat and refuses the dump, and the small-call inliner
  copied `pure ()` into one. Such a callee stays a call there (the twin runs it boxed). A dump that itself has
  such a constant in an unboxed function is still refused (`lower/err/ub_bool`).
- **Lifted lambdas of a generic imported definition.** `instReprTupleOfRepr` is compiled with its instances as
  parameters (`compileKeepInst`), in both exports; the second time the compiler reuses the lambdas it lifted the
  first time and does not return them, and what `compileKeepInst` had returned was not remembered. It is put in
  the lambda cache now, and lambdas of the `_redArg` form are taken from it too.

What was not covered then: `repr` of a `Float` (refused at export, `UInt64.toFloat`) and `Id.instMonad` handed to a
generic callee (no value; the program stopped at run time with the same projection message, not at export). Both
are done in the section "Monad dictionaries a callee reads; `Float` as text" below. A `Format` with tags or `fill`
groups is lowered like the rest but no fixture prints one.

Fixtures: `tests/lean-pathb/diff/Show.lean` prints `repr` of Nat (also a bignum), Int (negative too), Bool, Unit,
Char and String with escapes and non-ASCII, Option, pairs and triples, lists (short, nested, and long enough to be
broken), an Array, an enumeration, nested structures and inductive types with `deriving Repr`, `reprPrec`,
`reprArg`, and `Format.pretty` at widths 40 and 30, and is compared with `lean --run` on three arguments; in
`tests/lean-pathb/proofs`, `runGenericMonad` (a generic monadic function run in `StateM`, using `bind`, `pure`,
`<$>`, `<*>`, `<*`, `*>` of the dictionary, and a `modify` applied to its state), `runAppendInst` (`++` at an
instance of the program, applied and folded, and `==`/`!=` on positions) and `runRepr` (a hash of `repr` texts);
`tests/lean-pathb/lower/unit_callee_in_unboxed.lcnf` for the inliner.

Instructions (callgrind, same drivers and answers as above), before and after: autograd 1,160,173,358 and
1,160,173,412; vision 11,504,595,746 and 11,504,598,513; arithmetic 7,451,351,874 and 7,451,349,852 (varied),
4,681,873,539 and 4,681,871,512 (repeated).

## Monad dictionaries a callee reads; `Float` as text (2026-12-29)

**`Id`.** `Id.instMonad` handed to a function that is generic in its monad (`@[nospecialize]`, or one the compiler
does not specialize) is a value now: `__dict.Id.instMonad`, eight functions of the dump in the shape of the
`StateT` ones (over `Id`, `bind x f` is `f x`, `pure x` is `x`, `f <$> x` is `f x`; the thunk of `<*>`, `<*` and
`*>` is run even where its value is dropped). It is built where it is needed and nowhere else: at a projection of
the instance in the function that binds it (`pure` taken out and captured by a lambda; this was refused as "use of
an erased or skipped value"), as an argument of a callee that reads the parameter, and as an argument of a closure.
A function that only knows `Id` emits what it did. The ten new functions (these and two `Float` wrappers) are the
last of the dump, so no index of an existing function moves.

**Does the callee read it?** `paramRead` answers for a function of the unit and a parameter: it does when it
projects a field out of it, applies it, returns it, or hands it to a closure or a join point; it does not when it
ignores it, tracks it by its type, or only hands it on to a function that does not read it (a recursive call hands
it to itself). An argument of a constant the exporter lowers itself is not a read: there the parameter is an
ordinary variable, and the exporter refuses what it cannot do with it.

**`Except` and `Option`: refused at export.** Their dictionaries (`Monad`, `Applicative`, `Functor`, `bind`,
`pure`, `map`, `MonadExcept`, `throw`) have no value and no function of the dump builds one. Passed to a callee
that reads the parameter, the export stops with `refused: the Monad dictionary of Except/Option is passed to F,
which reads it (parameter i)`, where it used to write a program that stopped with "projection of a non-constructor".
The same for one handed to the closure an over-applied call returns. Building them like the `Id` one is the next
step (their `bind` and `pure` exist as wrappers); it was left because no program here needs it.

**`Float` as text.** `Float.toString` wrote `%g`; Lean's runtime writes `std::to_string`, which is `%f` (six digits
after the point, every digit before it: 309 for the largest double), and `NaN`, `inf`, `-inf` whatever the sign and
payload of a NaN. The runtime does the same now, with the C library's `%f` (exact in glibc, which is what was compared, and in musl;
other C libraries were not run). `repr` of a `Float` is Lean's own instance (`if x < 0 then (text in parentheses when an argument) else text`)
and needed three small things: `UInt64.toFloat` of a literal (the `0` it compares with: the Nat word; a `UInt64`
that is not a literal is still refused, the route has no `UInt64` arithmetic), and `Float.toString` and `Float.neg`
as values (`instToStringFloat` and `instNegFloat` are them). Compared with `lean --run` over 18,672 values
(five texts each; the fixture keeps about 4,700 of them per argument): every power of two from 2^-1100 to 2^1100 (subnormals, zero, overflow), the same for 3 and
12345678901, both zeros, both infinities, NaN and its negation, scrambled 53-bit numbers at scrambled exponents,
decimal fractions, and `j / 128` and odd `j / 2000000` (halfway between two texts as often as not): the same bytes.
Lean prints `some -0.000000` and `some (-inf)` (its test is `x < 0`), and so does the route. Not compared: literals
with many digits (`Float.ofScientific` is `m * 10^e` or `m / 10^e` in the runtime, Lean scales by powers of 5 and 2
with a 64-bit mantissa, so a last bit can differ; six printed digits rarely show it) and a `Nat` above 2^64
converted to a `Float` (Lean truncates to 64 bits and then rounds, the runtime rounds once).

**An IO action is never `(unboxed)`.** Found by the `Float` fixture, older than it: an IO action that is only calls
and Nat arithmetic (`pows m (k + 1) = do show ..; pows m k`, whose lifted lambda is `call pows; return`) was
marked `(unboxed)`. The raw twin of such a function runs the call, sees a result that is not a small Nat (an
`EStateM.Result` never is one), and starts the function again on the boxed path: correct for a pure callee, but
here every line was written twice at each level, 2^k times at depth k, and a loop of 1100 steps did not end. A
function whose type ends in `EStateM.Result` is not marked now, and `Proved.reifyDecl` leaves such a function out
of the proved fragment (it marks as the exporter does, and the texts are compared). In the dumps of `lean/Main.lean`
and `lean/AutogradMain.lean` one function changes (`EStateM.instMonad._elam_2._redArg._lam_0` loses the mark);
nothing else differs but the ten functions at the end.

Fixtures: `tests/lean-pathb/diff/Show.lean` (the `Float` texts through IO actions that call themselves, a structure
with `Float` fields and `deriving Repr`, and `genLoop`/`genStep` run in `Id` by two callers, one of which takes
`pure` out of the dictionary) and `tests/lean-pathb/diff/Refused.lean`, whose entries `run.sh` expects to be refused
with the reason above while Lean runs them.

Instructions (callgrind), before and after: `nfcxx_ir check` on the largest golden 1,992,582,898 and 1,992,576,349;
`onnx_autograd` on `onnx_conv3d` 3,673,883 and 3,672,845. `Show.lean` with argument 998 is 5.06 billion (0.75 s),
most of it Lean's pretty printer measuring lines of 300 digits (`spaceUptoLine` by `String.get`/`next`), then the C
library's `%f` and big-number division for those digits.
