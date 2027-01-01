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
  loop's golden state is unchanged; `scripts/nfcxx-body.rb` drops the `-O` forms from `files` and
  passes `optlvl` instead, so the explicit `--c_to_obj_option` is the only `-O` the C compiler sees.
- `scripts/nfcxx-eccp-plan.rb`: the `--c_to_obj_option` takes the `optlvl` group (`-O2` when the
  group is absent, as before).
- `scripts/nfcxx-body.rb` `c_inputs` and `scripts/nfcxx-gcc-plan.rb` (the refusal/planning
  twin, both sites): `-O2` replaced by the recorded level.
- Covered by `tests/nfcxx-optlvl/run.sh` (planner honouring/defaulting, loop recording and
  refusals) and by `tests/nfcxx/loop-state.sh` still passing at its baseline.

`-Os`/`-Og` on the gcc backend now mean what GCC means by them, for the generated C. On Path B
they still do not switch anything (see below).

## Still missing, by ROI

### 1. Path B has no -O levels at all

Path B is the default backend and reads no `-O*`: `-O0` and `-O3` produce the same pipeline
(`scripts/pathb-cc.rb`, `tools/pathb-cg/opt.cpp`). The switches that exist are the fine-grained
`--no-*` ones (`docs/notes/pathb-cg.md`). A size level (`-Os`: smaller inlining budgets, no
unrolling) and a debug level (`-Og`: no inlining) are the cheap first steps; they are plumbing,
not passes.

### 2. No general unrolling

`opt.cpp` unrolls only small pointer-end loops, 4×. No peeling, loop rotation, runtime trip-count
peeling, software pipelining, loop distribution/interchange/tiling, or prefetching beyond the
vectorizer's pre-loop range checks. GCC/Clang `-O3` unrolls and peels hot loops by default.

### 3. No PRE or cross-block code motion

The e-graph pass resets memory state per block (`docs/notes/pathb-egraph-ssa-status.md:18`);
there is no partial redundancy elimination or GVN-PRE, and no cross-block load/store forwarding
beyond `opt.cpp`'s local forms. `docs/notes/pathb-rejected-optimizations.md` measured straight-line
dead-store elimination at 0.1% and rejected it; the path-sensitive version is still open.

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

AVX2 32-byte vectors only — no AVX-512 64-byte vectors, no gathers/scatters for computed indices
(`docs/notes/pathb-cg.md`), no FMA outside loops, no arm64 vectorizer at all. Many loops stay
scalar (calls, second exits, alias uncertainty, 64-bit mul/shift, conditional stores under SSE2).

### 7. No instruction scheduling

No target/latency-aware scheduling or macro-op fusion; `-fschedule-*` is silently accepted as a
no-op (`scripts/pathb-options.rb:OK`). The e-graph cost model ignores latency and register
pressure (`docs/notes/pathb-egraph.md:308-317`).

### 8. Smaller items

- Multiply-by-constant → shift: the e-graph has no wrapping shift
  (`docs/notes/pathb-egraph-ssa-status.md:20`).
- Weak constant propagation / SCCP with greedy per-class extraction.
- No tail duplication / block reordering beyond local forms.
- `-flto` thin LTO is partial; `-fprofile-generate`/`-fprofile-use` refused (above).

## Bottom line

On the gcc backend, `-O3` now reaches GCC/Clang as given (with `-fwrapv -fno-strict-aliasing`,
which the generated C needs). On Path B, expect roughly a QBE-like `-O2` with a good but limited
vectorizer: the missing `-O3`-class items are Path B levels, general unrolling, PRE/cross-block
memory optimization, IPA specialization, PGO, AVX-512/gathers, FMA outside loops, arm64
vectorization, and instruction scheduling.
