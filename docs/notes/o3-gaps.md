# -O3 gaps: what GCC/Clang -O3 does that nfcxx does not

Audit of the driver's `-O*` handling and of the passes behind it, against GCC and Clang `-O3`.
Written 2026-07-08 from the code as it stands; later work supersedes statements here.

## The headline

`-O3` was largely ignored. The argument loop dropped every `-O*` into `files` (it had no case for
it), and both gcc-backend C compiles hard-coded `-O2`:

- `scripts/nfcxx-eccp-plan.rb` — the EDG one-step call's `--c_to_obj_option -O2`
- `scripts/nfcxx-body.rb` — the `c_inputs` gcc call's `-O2`

So `--backend=gcc -O3` compiled the generated C at `-O2`, and Path B did not read the level at all.

## Done: -O* reaches the gcc backend

- `scripts/nfcxx-loop.rb`: `-O` (as `-O1`), `-O0/-O1/-O2/-O3/-O4/-Os/-Og` set the new `optlvl`
  scalar, last wins, default `-O2`. `-Ofast` and unknown `-O*` are refused (exit 2), as
  `scripts/driver-loop.rb` already did. The word stays in `files`, as the bash loop left it, so the
  loop's golden state is unchanged; the eccp call passes `optlvl` as `--c_to_obj_option` beside
  the trailing `-O*` word in `files`, as the bash oracle did (CI-proven: dropping it diverged
  from the `driver-argloop` golden).
- `scripts/nfcxx-eccp-plan.rb`: the `--c_to_obj_option` takes the `optlvl` group (`-O2` when the
  group is absent, as before).
- `scripts/nfcxx-body.rb` `c_inputs` and `scripts/nfcxx-gcc-plan.rb` (the refusal/planning
  twin, both sites): `-O2` replaced by the recorded level.
- Covered by `tests/nfcxx-optlvl/run.sh` (planner honouring/defaulting, loop recording and
  refusals) and by `tests/nfcxx/loop-state.sh` still passing at its baseline.

`-Os`/`-Og` on the gcc backend now mean what GCC means by them, for the generated C. The
freestanding planner (`scripts/nfcxx-freestanding.rb`) now records `optlvl` the same way and
uses it for its gcc C compile and its `pb_flags`.

## Done: Path B -O levels

See section 1 below: `scripts/pathb-cc.rb` maps `-O*` onto the IR passes, the inliner caps,
`--optsize` and vectorizing, and the driver threads `optlvl` into `pb_flags` (and the
`scripts/nfcxx-pathb.rb` twin) when it is not `-O2`. Covered by `tests/pathb-optlvl/run.sh`.

## Done: FMA contraction (scalar and vector)

`tools/pathb-cg/opt.cpp`'s `contract_fma` turns `a * b + c` (an `Add` whose one operand is a
`Mul` of the same class) into one `Fma` instruction (`vfmadd213sd`/`vfmadd213ss`, rounded once),
and `contract_vec_fma` does the same for a vectorized `VAdd` of a `VMul` (float lanes only, in a
wide block) into a `VFma` (`vfmadd213ps`/`vfmadd213pd`). Both run after vectorization so
vectorized loops keep their vectors. They are gated on `--fma` in `pathb-cg`, which the driver
emits only when the `-m` options have FMA (`-mfma`, or a `-march=` with FMA;
`PathbOptions.fma?`) **and** `-ffp-contract=fast` (`scripts/pathb-cc.rb`): contraction changes
the rounding, so neither flag alone is enough. Subtractions are not contracted (no FMA form
without negating the addend). Covered by `tests/pathb-fma/run.sh`.

## Still missing, by ROI

### 1. Path B -O levels (done, as plumbing over the existing switches)

`scripts/pathb-cc.rb` now maps `-O*` (last wins; the driver threads `optlvl` into `pb_flags`
only when it is not the `-O2` default): `-O0` keeps inline only (no `hoist-pure`, no vectorizing;
dropping inlining breaks `thread_local` in a new thread — `tests/cxx-driver` — and dropping
`--strip-leaf-eh` keeps `__gxx_personality_v0` in `-fno-exceptions` units — `tests/driver-vec-loops`),
`-Og`
keeps inline only with tight caps and no vectorizing, `-O1` runs `inline,hoist-pure` with
tighter inliner caps, `-O3`/`-O4` widen the inliner caps, `-Os`/`-Oz` set `--optsize` with
tighter caps. An explicit `--ir-opt=` or `--vectorize`/`--no-vectorize` wins over the level, in
either order; `-Ofast` and unknown `-O*` are refused. This is still plumbing, not passes:
`tools/pathb-cg` has no `-O0` codegen mode (its local passes always run), and the levels do not
yet change vectorization aggressiveness beyond on/off. `tests/pathb-optlvl/run.sh` covers it.

### 2. Unrolling: pointer-end and counter loops only

`opt.cpp` unrolls small pointer-end loops and counter loops (`i < bound` / `i >= bound` upward
and `i > bound` / `i <= bound` downward, signed or unsigned, `w` or `l`, any step up to 64, by
`sub` or `add` of a constant, with `Copy`/`Ext` pass-throughs between the phi and the header
test -- e.g. `extsw` of a `w` counter against an `l` bound), by a factor of 4 by default
(`--unroll=N`, a power of two 2..16, or `--no-unroll` in `tools/pathb-cg`; `pathb-cc` maps
`-funroll=N`/`-fno-unroll-loops` and takes unrolling off at `-O0`/`-O1`/`-Og`/`-Os`/`-Oz`). The
counter form proves the unrolled range in 64-bit preheader arithmetic (guard: at least one whole
copy) and leaves the remainder to the original loop. Still missing: peeling, loop rotation (beyond the existing `rotate_ivsr`),
runtime trip-count peeling, software pipelining, loop distribution/interchange/tiling, and
prefetching beyond the vectorizer's pre-loop range checks. GCC/Clang `-O3` unrolls and peels hot
loops by default.

### 3. PRE (done: pure-computation insertion at joins)

`opt.cpp`'s `pre()` inserts a pure scalar computation made in every predecessor of a join, whose
operands dominate the join and whose results are used only in the join or blocks it dominates,
once at the top of the join; a join phi whose every arg is one of the predecessor copies is dropped
for the inserted value. GVN is dominance-aware across blocks and forwards loads from dominating
stores, including diamond joins via materialized phis. The e-graph pass still resets memory state
per block (`docs/notes/pathb-egraph-ssa-status.md:18`). `docs/notes/pathb-rejected-optimizations.md`
measured straight-line dead-store elimination at 0.1% and rejected it; the path-sensitive version is still open.

### 4. IPA is partial LTO only

`-flto` merges units and re-inlines (`docs/notes/pathb-lto.md`), with some const-param propagation
and devirtualization. Missing vs GCC/Clang `-O3`+LTO: constant propagation across functions in
general, hot/constant-argument cloning, whole-program devirtualization beyond LTO, function
merging (ICF), cross-TU inlining without `-flto`.

### 5. No PGO

`-fprofile-*`/`-fcoverage` are refused (`scripts/driver-loop.rb:126`); `docs/notes/profile-format.md`
says PGO is not implemented. `--profile`/`--profile-ir` only count. No profile-guided layout,
branch weighting, or hot/cold splitting.

### 6. Vectorizer gaps

64-byte vectors exist for narrow lanes (`-Yz`/`-Yw`, `plan(64)` with `straight()`), and 4-byte
gather loads for computed indices (`VGather`), but double loops stay at 32 bytes: `plan(64)`
rejects `most == 8` unless `doubled()` (two 32-byte vectors, integer lanes only). No arm64
vectorizer at all. Many loops stay scalar (calls, second exits, alias uncertainty, 64-bit
mul/shift, conditional stores under SSE2). FMA contraction (scalar and vector) is done (see
"Done: FMA contraction" below).

### 7. Instruction scheduling (basic, in pathb-cg)

`opt.cpp`'s `schedule` runs as the last pass of `optimize()`: a per-block list scheduler over
pure scalar and vector instructions, respecting data dependences (including `Fma`/`VFma`'s
`aux` addend and a `Maskstore`'s `aux` value) and keeping loads, stores, gathers and calls
in order, prioritized by critical-path height with rough latencies (a vector divide is 12,
shifts/broadcasts 1) and a per-architecture issue width (4 on x86-64/arm64, 2 elsewhere).
Independent work floats above long-latency instructions (a load above an `idivq`, a
broadcast above a `vdivpd`). It is on by default (`--no-schedule` in `tools/pathb-cg`,
`-fno-schedule-insns` via `scripts/pathb-cc.rb`) and covered by `tests/pathb-schedule/run.sh`
and `tests/pathb-vec-schedule/run.sh`. Still missing: macro-op fusion and scheduling across
basic blocks. The e-graph cost model still ignores latency and register pressure
(`docs/notes/pathb-egraph.md:308-317`).

### 8. Smaller items

- Multiply-by-constant → shift: done in `pathb-cg` (`Mul` by a power of two → `Shl`) and in the
e-graph (`multiply_to_shift` via the wrapping `wshl` op); the note at
  `pathb-egraph-ssa-status.md:20` is stale.
- Weak constant propagation / SCCP with greedy per-class extraction.
- No tail duplication / block reordering beyond local forms.
- `-flto` thin LTO is partial; `-fprofile-generate`/`-fprofile-use` refused (above).

## Bottom line

On the gcc backend, `-O3` now reaches GCC/Clang as given (with `-fwrapv -fno-strict-aliasing`,
which the generated C needs). On Path B, expect roughly a QBE-like `-O2` with a good but limited
vectorizer: the missing `-O3`-class items are general unrolling, IPA specialization, PGO,
and arm64 vectorization.
