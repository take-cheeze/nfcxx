# Contrastive probes for the x86-64 back end

`tools/probes/probe.rb` times pairs of functionally equivalent instruction sequences (A and B) that differ in one controlled
way, on the machine it runs on, and asks `llvm-mca` the same question. It is the first step of a method taken from PAIR-V
(arXiv:2612.23059, probe-guided LLVM backend optimization for RISC-V vector processors): find out which code form is faster
on the target *before* writing a scheduling, rematerialization or register-assignment rule, then see whether the form
occurs in real compiler output, and keep a rule only when it passes the output check and a benchmark.

```
ruby tools/probes/probe.rb                  # all probes, measured and modeled
ruby tools/probes/probe.rb --only=f1,x1 --no-mca --iters=2000000
ruby tools/probes/probe.rb --list           # what each probe compares, and what is expected
ruby tools/probes/probe.rb --mca-cpu=znver4 # the model of another core
tests/probes/run.sh                         # smoke test
```

## How a probe is built

The variants are generated as Intel-syntax asm, so the order and registers are exactly what the probe says whatever compiler
is around (`tools/probes/main.c` is the timing driver). Each runs its body in a loop whose result feeds its own input, so
the out-of-order window cannot hide a longer chain behind the next iteration. Times are TSC ticks per iteration, minimum of
`--reps` runs, A and B alternated, pinned to one CPU; only the ratio B/A is comparable.

Two controls run before a time is reported (PAIR-V checks the same two things): the live-out registers of A and B must be
bit-identical, and a `:reorder` probe must have the same instruction multiset in A and B.

| probe | A | B |
|---|---|---|
| f1 dependence depth | `a^b^c^d^e^f` as a chain | the same as a tree |
| f2 cross-unit scheduling | a `pmuludq` chain, then a `pshufd` chain | the two interleaved |
| f3 unequal chains | S T L S T L L L L L | L S T L S T L L L L |
| f4 live range | `t=x^y` reloaded from a stack slot after W | `t` recomputed after W |
| f5 load placement | the load after independent work | the load right after its address |
| x1 false dependence | `cvtsi2sd` into a register still holding the last result | `xorps` zeroing first |

x1 is the x86 relative of PAIR-V's WAR/WAW diagnosis. Hardware renaming removes true name dependences, but an instruction
that reads its destination for a merge (`cvtsi2sd`, `sqrtsd`, `popcnt`, partial-register writes) still chains iterations.

## First results (a virtualized Xeon, 2.1 GHz; not a reference machine)

| probe | B/A measured | llvm-mca A, B (cycles) |
|---|---|---|
| f1 | 0.60 (B faster) | 5.0, 3.0 |
| f2, f3, f5 | 1.00-1.01 (no difference) | equal |
| f4 | 1.03 | 4.0, 4.0 |
| x1 | 0.3-0.4 (B faster, varies run to run) | 7.0, 8.0 |

f2, f3 and f5 are no difference as expected for a core with a large window: the order within a loop body does not matter when
the chains are independent. So a scheduling pass for QBE's amd64 output has little to gain from these shapes. f1 (shortening a
dependence chain) and x1 (breaking a false dependence) do matter.

x1 is where the model misleads: `llvm-mca` does not model the `cvtsi2sd` merge dependence, and calls B slower, while the
hardware runs it 2.5-3.5x faster. A modeled answer is a filter, not a verdict.

## Compiler mode

```
ruby tools/probes/probe.rb --compile a.cpp b.cpp                 # c++ -O2 -c + objdump, or ./nfcxx when build/edg exists
ruby tools/probes/probe.rb --compile --cxx="./nfcxx --backend=pathb" -v src/*.cpp
ruby tools/probes/probe.rb --compile some.s                      # an asm file as it is
```

`tools/probes/asmscan.rb` reads the emitted AT&T asm one basic block at a time. A `.cpp` is compiled with `-c` and read from
`objdump -d` (the driver has no `-S`; a block starts at each branch target); a `.s` is read as text. It counts and counts the two forms
the probes measured as costing time: **chains** (f1: four or more `op src, %dst` of one associative opcode into one register,
where a tree is shallower) and **merges** (x1: `cvtsi2sd`, `cvtss2sd`, `sqrtsd`, `roundsd`... into a destination that is not
zeroed first; split into `open`, the last writer is outside the block, so possibly a loop-carried false dependence;
`chained`, last written by an arithmetic instruction; `renamed`, by a full-register move; `zeroed`, by `xorps`/`pxor`). A
finding is a candidate: it costs cycles only on a critical path, which the probes measure and the scan does not. `-v` lists
the findings. `tests/probes/asm/forms.s` pins the counts.

## Scan of nfcxx output (Path B, QBE 973c56f9; gcc and clang for comparison, all -O2 or the Path B default)

Corpus: `tests/bench/backend/*.cpp`, `tests/vectorize/*.cpp` and the `tests/cases/*.cpp` that mention `double`/`float`/`sqrt`
(the ones that compile with each compiler; 3 fail with nfcxx, 10 with gcc, 12 with clang, on GNU/Clang-only builtins).

| compiler | chains | merges | open | chained | renamed | zeroed |
|---|---|---|---|---|---|---|
| gcc | 0 | 9 | 0 | 0 | 0 | 9 |
| clang | 0 | 8 | 3 | 0 | 0 | 5 |
| nfcxx (Path B) | 1 | 11 | 9 | 2 | 0 | 0 |

gcc and clang rebalance an XOR chain into a tree and put a `pxor`/`xorps` before most `cvtsi2sd`; **QBE's amd64 emit never
does**: all 11 of nfcxx's merging conversions are `open` or `chained`. The one chain is four `add`s into `%eax` in
`qbe_builtins_libc.cpp`, depth 4 against 3, not worth a pass.

Most findings sit in one-time setup (the `main` of each bench), where they cost nothing. The costly shape is a conversion in a
loop whose destination was last written by the previous iteration's result, the `chained` case of x1. `tools/probes/cases/fill.cpp`
(`o[i] = (float)(i % 97) * 0.5f`, 16K elements x 20000) is such a loop:

| build | time |
|---|---|
| nfcxx, Path B | 0.94-0.97 s |
| gcc -O2 / clang -O2 (vectorizer off) | 0.41-0.49 s |
| nfcxx's loop as asm, plus `xorps %xmm0,%xmm0` before the `cvtsi2ss` (`tools/probes/cases/fill-ab.sh`) | 0.38-0.58 s |

The A/B script reconstructs nfcxx's loop instruction for instruction (A reproduces its 0.95 s) and adds the one `xorps` (B); both
print the same sum. So on this machine the missing zeroing idiom accounts for about a factor of two on a loop of this shape;
the gap to gcc is that one instruction. (Times are noisy on this virtualized Xeon: take the minimum.)

## The fix (applied: take-cheeze/qbe `claude/amd64-zero-cvt-dest`, `3rd/qbe` bumped to it)

`docs/notes/qbe-upstream/0001-amd64-zero-the-destination-of-cvtsi2ss-sd-cvtss2sd-a.patch`: in `amd64/emit.c`, `emitins` emits
`xorps %dst, %dst` before `cvtsi2ss`/`cvtsi2sd` and before `cvtss2sd`/`cvtsd2ss` when the destination is not the source (then the
dependence is a true one, and zeroing would destroy the input). `xorps` leaves the flags alone, so it is safe between a compare
and its branch, and the renamer treats it as a zeroing idiom. Nine lines.

| check | before | after |
|---|---|---|
| scan of the corpus above, nfcxx: merges zeroed / open / chained | 0 / 9 / 2 | 11 / 0 / 0 |
| `fill.cpp`, nfcxx (4 runs, same host, noisy) | 0.95-0.97 s | 0.46-0.66 s |
| `fill.cpp`, gcc -O2 / clang -O2, same runs | | 0.40-0.61 s / 0.44-0.73 s |
| output of `fill.cpp` | 393018.0 | 393018.0 |
| `make check` in 3rd/qbe | all fine | all fine |
| `tests/run.sh` (pathb), `tests/vectorize/run.sh` | | all ok |

The commit is `cbd9348` on branch `claude/amd64-zero-cvt-dest` of take-cheeze/qbe, on top of the commit `3rd/qbe` already pinned
(973c56f, the tip of `claude/arm64-epilogue-ins-an5m`, not of qbe's `main`), so the bump brings in only this change. The branch must
stay in qbe until it is merged there (a submodule pointer to a deleted branch's commit cannot be fetched by a fresh clone). The patch
file stays in `docs/notes/qbe-upstream/` for the record; it applies to 973c56f and to a checkout of the branch alike. Cost: one extra instruction (no uop) per conversion, 3 bytes of code. Not measured: a
conversion-heavy loop whose destination is not on a dependence chain, where the `xorps` should be free but has not been timed;
nor `--compile` on a corpus beyond the one above.

## Not done

- The scan counts candidates in whole files, not frequencies weighted by loop depth; a profile
  (`nfcgrind`, `--profile-ir`) would say which findings are hot.
- The corpus is small and mostly tests; a numeric program set (the repo's own benchmarks beyond `tests/bench/backend`) would give
  a better count.
- No pass is changed. A finding becomes a QBE rule only if the pattern is in hot loops of real programs and the gain survives
  a benchmark gate (`nfcgrind` Ir counts are deterministic) and `tests/run.sh`.
- One machine, TSC ticks. A run on bare metal with `perf stat` and on other cores (`--mca-cpu`) would tell how far the
  results travel.
