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
ruby tools/probes/probe.rb --compile a.cpp b.cpp                 # c++ -O2 -S, or ./nfcxx when build/edg exists
ruby tools/probes/probe.rb --compile --cxx="./nfcxx --backend=pathb" -v src/*.cpp
ruby tools/probes/probe.rb --compile some.s                      # an asm file as it is
```

`tools/probes/asmscan.rb` reads the emitted AT&T asm (gcc, clang, QBE) one basic block at a time and counts the two forms
the probes measured as costing time: **chains** (f1: four or more `op src, %dst` of one associative opcode into one register,
where a tree is shallower) and **merges** (x1: `cvtsi2sd`, `cvtss2sd`, `sqrtsd`, `roundsd`... into a destination that is not
zeroed first; split into `open`, the last writer is outside the block, so possibly a loop-carried false dependence;
`chained`, last written by an arithmetic instruction; `renamed`, by a full-register move; `zeroed`, by `xorps`/`pxor`). A
finding is a candidate: it costs cycles only on a critical path, which the probes measure and the scan does not. `-v` lists
the findings. `tests/probes/asm/forms.s` pins the counts.

What the host compilers do: gcc and clang rebalance a five-term vector XOR chain into a tree (f1 is not missed), gcc puts a
`pxor` before `cvtsi2sd` and clang an `xorps` in loops, but clang `-O2` leaves `cvtsi2sd %edi, %xmm1` in a straight-line
function unzeroed (one `open` finding). Over `tests/cases/*.cpp` (front-end tests, little numeric code) gcc and clang report
0-1 chains and 1 merge each, so that corpus says nothing yet. The numbers that matter are the ones for `./nfcxx` on numeric
programs; those have not been taken.

## Not done

- `./nfcxx` has not been run through `--compile`: the EDG build is not in this checkout, so the driver's asm flag (`-S`) is an
  assumption, and QBE's asm may need extra parsing (directives, `.L` labels are skipped, other label styles are not tried).
- No pass is changed. A finding becomes a QBE rule only if the pattern is in hot loops of real programs and the gain survives
  a benchmark gate (`nfcgrind` Ir counts are deterministic) and `tests/run.sh`.
- One machine, TSC ticks. A run on bare metal with `perf stat` and on other cores (`--mca-cpu`) would tell how far the
  results travel.
