# Lean LCNF to Path B IR (first subset)

Status, 2026-11-30: working end to end. `tools/lean/lean_lower` lowers the v0 LCNF dump
(`lean/LeanPathB/Export.lean` documents the format; the real `LCNF.Decl` walk lands there
when a `lake` toolchain is available) to Path-B IR, through `scripts/pathb-qbe-emit.rb` +
`3rd/qbe/qbe` + `cc`, and the tier (`leanrt_note_call`/`leanrt_tier_try` in
`tests/lean-pathb/runtime/leanrt.c`) specializes hot functions to cached C. Template:
`tools/cpython/` + `docs/notes/cpython-pathb.md`.

## Pipeline

```
.lcnf dump -> lean_lower > module.ir   # S-expr dump, see tools/lean/lean_lower.hpp
    -> IR text (producer "lean-lcnf-<toolchain>")
    -> scripts/pathb-qbe-emit.rb -> QBE IL -> 3rd/qbe/qbe -> assembly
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

## Tier (general-Lean closures, first shape)

Mirrors `lib/ast/nfcast_tier.cpp`: count (`LEANTIER_THRESHOLD`, default 2000) ->
compile C to `$TMPDIR/lean-tier-$uid/t-<hash>.so` (`cc -O2 -shared -fPIC`, `0700` cache
dir semantics: owned, non-group-writable) -> `dlopen` -> entry guards (every param
small-Nat) -> fallback. Inside the body, `__int128` fast paths bail to the generic
`leanrt_nat_*` helpers on overflow, so the tier never miscompiles; `call` ops refuse
a tier version (like `kMaxVersions` giving up). `LEANTIER=0` disables;
`LEANTIER_STATS=1` prints `compiled/cache_hits/guard_misses/aborts` at exit.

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

`tests/lean-pathb/lower/run.sh` (needs `ruby` + `3rd/qbe/qbe`; GMP when the headers are there):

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
  reads the heap tag as a small int. RC field set, no dec (same leak policy).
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
- **RC**: refcount field + inc on capture. No dec yet: values leak (like mpy's
  "no GC yet: kept"); precise decrements need LCNF liveness.
- **IO**: World token (`(world)`, unique per call) + `RESULT_OK/ERROR` payload
  copying + `leanrt_io_monomsnow` + `(tagof)` for casing + `(extern ...)` direct
  runtime calls. Mechanism proven by a hand-written test (`ioclock`: tag the
  Result, switch on it). General IO (bind via instances, strings, println)
  refuses by name (`IO action (...) needs World threading and bind`); `cases`
  dispatches on arm names so `decide`-coerced `Bool` with a `Nat` type still maps.
- **Inlining note**: `leanf_apply` arms are direct calls (no tier); leaf inlining
  (`LEAN_PATHB_NOINLINE=1` to disable) skips ub calls. `pap`/`apply`/`extern`/
  `world`/`tagof` bail the ub body to the boxed path.

## Unboxed chaining + leaf inlining (2026-11-30)

Two call-overhead removals on top of plain ub calls:
- **ub→ub direct calls**: an unboxed body calls an unboxed callee directly on raw
  longs (no LO boxing roundtrip). Sound because `lslots` only ever holds small
  values or the body bailed already; a nested bail propagates via `goto "bail"`.
  On fib(33) (recursive): boxed 200ms → ub→ub 25ms (~8x), vs Lean AOT 19ms.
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

IO bind via typeclass instances, strings/println, general ctors beyond
Nat.zero/succ and Bool.false/true, precise RC decrements (needs LCNF liveness),
`.fun` leftovers that survive lambda lifting (refused by name), `implemented_by`
fast paths, exhaustive-`default` removal for non-Bool switches. Recursion depth
is limited by the C stack, not by Lean's stack.
