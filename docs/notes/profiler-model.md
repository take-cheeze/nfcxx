# Profiler: the performance model and where its data lives

This note is the design for the model that turns profile data and machine parameters into predictions and diagnoses. The
collection side is in `docs/notes/profiler.md` (runtime, string table, `--profile`), and the file format in
`docs/notes/profile-format.md`. Nothing in this note beyond the importer is implemented.

## Inputs

Three kinds of data, kept apart so that each can be reused:

| Input | Source | Where it is stored |
| --- | --- | --- |
| **Program behaviour**: per-site calls, inclusive and exclusive time, timeline | `lib/prof` profile file | SQLite, `runs` and `sites` (done: `tools/prof/prof2sql.c`) |
| **Machine parameters**: cores, cache sizes and line sizes, ISA flags, clock, measured peak instruction rate and L1, L2, L3 and memory bandwidth (flop rate later) | `lib/prof/nfcxx_machine` probe | SQLite, the text in `runs.machine` (a `machines` table is planned) |
| **Workload counts**: allocations and bytes, compute operations, input sizes | counters (planned); compute operations for C from callgrind | SQLite, `sites` columns (`self_instructions` done) and `size_samples` (planned) |

The model reads the three and writes predictions and diagnoses. It never reads the hardware directly, so a model run on
stored data gives the same answer on any machine.

## Models

Each model is a short function from the inputs to a number that can be checked against a measurement.

### 1. Roofline (per site)

Attainable performance is `min(peak_flops, bandwidth * intensity)`, where intensity is compute operations over bytes moved
(Williams, Waterman and Patterson, 2009). For a site:

- `intensity = compute_ops / bytes`, with bytes from the allocation and load/store counters.
- The site is **compute-bound** when its intensity is above the machine's balance point `peak_flops / bandwidth`, and
  **memory-bound** below it. The diagnosis is the ratio of its measured rate to the bound that applies.

Machine side: `peak_flops` from the probe's flop-rate microbenchmark, `bandwidth` from its streaming read. Both are noisy on a
shared host, so the stored value is the best of several runs with the spread kept beside it.

### 2. Cache knees (per site, from the size fit)

The size-to-cost fit (earlier design) gives cost against input size. A change of slope where the working set crosses a
cache capacity is a knee. The model predicts the knee at the L1, L2 and L3 sizes from the machine record and reports the
measured knee beside them. A knee at a different size is a finding: either the working set is not what the size measure
says, or the cache sizes in the machine record are wrong (the probe's L3 figure needs checking on bare metal).

### 3. ECM, Execution-Cache-Memory (per loop; later)

Hager and Treibig's model gives the time of a loop as in-core time plus one transfer time per cache level, using per-level
bandwidths. It is more accurate than roofline for loops but needs the per-iteration data traffic per level. The first
version uses the counters at the level of a site; ECM is added once loop-level counters exist.

### 4. Amdahl and LogP (for threads)

The critical path (timeline, `waits_for`) gives the serial part of a run. Amdahl's law then bounds the speed-up from more
threads: `speedup <= 1 / (serial + (1 - serial) / threads)`. For the cost of waiting, LogP (Culler et al., 1993) gives the
latency `L`, overhead `o` and gap `g` of a synchronisation. The probe would measure them with a ping-pong between two
threads; the first version uses only Amdahl.

## Outputs

- A per-site table: calls, inclusive and exclusive time, intensity, bound, achieved fraction of the bound.
- A per-run critical path, with the serial fraction and the Amdahl bound.
- Knee reports for sites with a size fit.
- Every output records the machine it was computed for, so a result is never compared with a result from another machine
  without the difference being visible.

## SQLite layout

What exists (`tools/prof/prof2sql.c`, test `tests/prof/sqlite.sh`):

- `runs(run_id, source, imported_at, format_version, events, threads, open_calls)`
- `jit_regions` and `jit_insns`: the nfcast JIT's per-instruction samples (schema version 3, `docs/notes/profile-format.md`,
  "JIT instruction samples"), joined to `sites` on `(run_id, site)`.
- `ir_lines`: per-line instructions and bytes loaded and stored of a `--profile-ir` run (schema version 4,
  `docs/notes/profile-ir.md`, "Into SQLite"). The model reads its bytes ("Roofline from the bytes").
- `sites(run_id, site, name, calls, inclusive_ns, exclusive_ns, self_instructions)`, key `(run_id, site)`. The last column
  is the compute count of a C site: callgrind's self Ir of its function, NULL unless prof2sql is given a callgrind file
  (`docs/notes/profiler.md`, "Compute counts").

Planned:

- `machines(machine_id, cpu_model, isa_flags, ncpu, caches_json, clock_ghz, bandwidth_gbps, flops_gflops, probed_at)`, and
  `runs.machine_id` to link each run to the machine it ran on.
- `sites.allocs`, `sites.alloc_bytes`, and `sites.intensity` (computed). `compute_ops` is `self_instructions` for C (callgrind
  Ir, which counts the hook set-up too); nfcast will need its own count from node evaluations.
- `size_samples(run_id, site, size, cost_ns)`: sizes of single calls within a run. The fit over whole runs uses
  `runs.input_size` ("Growth with the input size").
- `edges(run_id, from_id, to_id, kind)` for `waits_for` and the call tree, for the critical path.

The exporter that reads the file and the importer keep the schema version in a table, so a database made by an older
importer is detected rather than misread.

## Why SQLite and not Chrome trace or pprof for this

Chrome trace and pprof are views of one run. The model needs to compare many runs and many machines, which is a query
problem, and SQLite answers those queries with plain SQL (`SUM`, `GROUP BY`, a join of runs and machines). The file format
stays small and fast to read at compile time; the database is for analysis only and is never on the path of the JIT or the
compiler.

## Validation

- The exclusive times of all sites in a run add up to the inclusive time of the thread's top-level calls. This is tested
  now (`tests/prof/dbcheck.c`).
- Roofline predictions are checked against a microbenchmark with a known intensity (a streaming sum and a dense multiply)
  before they are trusted on a program.
- The compute counts of C sites are checked against callgrind (`tests/prof/callgrind.sh`, a separate test): callgrind's self
  Ir sums to its totals, each site's profile calls equal callgrind's calls to it, and each site's `self_instructions` equals
  the self Ir of its function found through nm.
- Knee predictions are checked by running the same site at sizes either side of the predicted knee.

## Caveats

- A model is only as good as its parameters, and a VM reports nominal values (the 2.30 GHz clock, the 504 MB L3 seen here).
  Every stored parameter carries how it was obtained.
- Hardware counters are not available on this machine (no CPU PMU in `/sys/bus/event_source`), so intensity uses our own
  counts, not measured cache misses. Simulated misses from `valgrind --tool=cachegrind` (installed here) can stand in for
  them on a development run.
- Roofline and Amdahl describe averages. A site can be memory-bound for one input and compute-bound for another, which is
  what the size fit is for.

## Order of work

1. Machine table and the probe's output stored with each run.
2. Roofline classification per site, once the compute and allocation counters exist.
3. Size samples and knees.
4. Amdahl bound from the critical path.
5. ECM and LogP, when loop counters and the synchronisation probe exist.

## The machine probe (implemented)

`lib/prof/nfcxx_machine.c` (test: `tests/prof/machine.sh`) runs at the start of a profile taken with `NFCXX_PROFILE_BENCH=1`
and writes its figures into the machine record, the text kept in `runs.machine`. It takes about 0.4 s, most of it the buffer
larger than the L3.

| Line | What is measured |
| --- | --- |
| `clock` | a chain of dependent register adds (latency 1), so adds per ns is the clock in GHz |
| `peak instr` | instructions per ns, the best of independent adds on eight registers and the same mixed with L1 loads; the loop counter and branch are counted |
| `L1 bandwidth`, `L2 bandwidth` | reads of a buffer half the cache's size, with the widest vector loads the CPU has (16, 32 or 64 bytes), and with 8-byte loads beside it |
| `L3 bandwidth` | the same from a buffer four times L2, at most half of L3 |
| `mem bandwidth` | a streaming read of a buffer just larger than the L3, with the widest loads |

All are single-thread and the best of several runs. On x86-64 and aarch64 the timed loops are inline asm, so the figures do
not depend on how the runtime was compiled (`-O0` included) and nothing is folded or vectorised: a chain of `add $1` is
folded away by recent Intel cores, so the addend is always a register. Other architectures use C loops, whose figures depend
on the compiler.

One VM (Xeon model 167, nominally 2.30 GHz, 4 CPUs, other work running): clock 3.8 GHz, peak 21 G instr/s (5.5 per cycle),
L1 420 to 460 GB/s (64-byte; 88 with 8-byte), L2 160 to 205 (45), L3 23 to 29 (19 to 28), memory 11 to 17. The spread is
the host's noise; memory varies the most.

**L3 buffer size.** The VM reports a 504 MiB L3, but a sweep of buffer sizes shows one plateau from 4 to 32 MiB (23 to 29
GB/s) and memory's speed from 128 MiB, so half of the reported L3 would have measured DRAM. Four times L2 (8 MiB here) is
past L2 and well inside what a core gets. The figure is therefore one core's near-L3 rate, not the whole cache's. It is
`not measured` when there is no L3, or when half of it is less than twice L2.

**Other builds** (GCC 13, no warnings, `tests/prof/machine.c` passes):

- aarch64: the asm loops run to the end under `qemu-aarch64` (user mode). Its rates are the emulator's, so only that they
  run is checked there. CI's arm64 job runs `tests/prof/machine.sh` on hardware and prints the figures in its log.
- 32-bit x86 (`gcc -m32`) has asm loops of its own. Three scratch registers are left beside the loop's operands, and 24 adds
  on three registers are three dependency chains (three a cycle at most), so the peak loop uses `lea`, which does not read its
  destination. The 8-byte loads are SSE2's `movq`. On one VM (Xeon, nominally 2.10 GHz), five 32-bit builds against two 64-bit
  ones: peak 17 to 22 G instr/s (19), L1 361 to 431 GB/s (399 to 402; 8-byte 74 to 94 against 77 to 80), L2 152 to 178 (169 to
  172). The C loops that it took before gave about 3 G instr/s and 14 GB/s.
- Other architectures still take the C loops: treat their figures as lower bounds, not roofs.

## Roofline from the bytes (implemented)

When the run has a `--profile-ir` file with the byte events (`NFCXX_PROFILE_IR_BYTES=1`, added with `prof2sql`), `model`
makes one row per function of `ir_lines` instead of one per site: work is its instructions, traffic the bytes it loaded and
stored, the stack's left out. No callgrind run is needed.

```
NFCXX_PROFILE=p.prof NFCXX_PROFILE_BENCH=1 ./prog_profile    # built with --profile
NFCXX_PROFILE_IR=p.cg NFCXX_PROFILE_IR_BYTES=1 ./prog_ir     # built with --profile-ir
prof2sql p.prof DB p.cg && model DB
```

### Which roof is used when

Nothing records which level of memory a function's bytes came from, so the choice depends on the record.

| Record | `attainable` and `eff` | `bound` |
| --- | --- | --- |
| peak and L1 (current probe) | `min(peak, L1 x intensity)`, a ceiling | `compute`, `mem-if-DRAM`, `mem-if-L3`, `mem-if-L2` or `memory`; plus a `data` column |
| clock and memory only (older probe) | `min(clock x 1 IPC, DRAM x intensity)`, the pessimistic case | `compute` or `memory` |
| no clock or bandwidth | `n/a` | `n/a` |

- `bound` with the cache figures: `compute` means compute-bound even with every byte from memory; `memory` means
  memory-bound even with every byte from L1; `mem-if-L2`, `mem-if-L3` and `mem-if-DRAM` mean memory-bound only if the data
  comes from that level or farther.
- `data` is the farthest level whose roof still allows the measured rate: `DRAM`, `L3`, `L2` or `L1` (`none` without traffic), and
  `over` when the rate is above every roof. It is a limit, not a measurement: a slow function fed from L1 also reads `DRAM`.
- A record without the L3 line (an older probe, or an L3 that was not measured) has no L3 roof: data there arrives faster
  than the DRAM roof, so such a function reads `L2` in `data`, and `mem-if-L3` is not given.

### What remains approximate

- **`eff` is against the L1 ceiling**, so it is pessimistic (low) for a function whose data does not fit in a cache: a
  streaming read from memory at full speed shows a few percent. Read it with `data`.
- **The ceiling assumes the widest loads.** Code that loads 8 bytes at a time cannot reach it; the record has the 8-byte
  figures, which the model does not use.
- **The peak is for integer adds and loads.** Divisions, floating-point chains, mispredicted branches and dependent
  instructions run well below it; a mix with stores could pass it a little.
- **An older record** keeps the old arithmetic: one instruction per cycle and the DRAM's roof, so its efficiency can pass
  100%.
- **Time comes from the other build.** The efficiency needs a site of the same name as the function, and only one function
  of that name; else it is n/a. Static functions (sites named `+0x<offset>`) and C++ functions (a mangled site against a
  demangled function) do not match. The two builds can also differ in what is inlined.
- A lines-only run has no machine record: the intensity is printed, the bound is not.

## Growth with the input size (implemented)

`tools/prof/complexity.c` (test: `tests/prof/complexity.sh`) fits how each quantity grows over runs of one program at several
input sizes. Nothing records a run's size by itself: it is given at import.

```
for n in 1000 2000 4000 8000 16000 32000; do
  NFCXX_PROFILE_IR=$n.cg NFCXX_PROFILE_IR_BYTES=1 ./prog $n     # built with --profile-ir
  prof2sql $n.cg DB --size $n
done
complexity DB            # or: complexity DB --top 50 RUN...
```

It prints, for the whole program and per source line, the growth of instructions and of bytes loaded and stored, and, for
`--profile` runs, per site the growth of exclusive time and allocated bytes (not peak memory). Each is fitted as
`a + b g(n)`, `g` one of 1, log n, n, n log n, n^2, n^3, by least squares on the relative error; `a` takes the constant
start-up and set-up, so no baseline run is needed. The verdict is the simplest `g` about as good as the best; `n|n log n`
says two fit about alike, `none` that nothing fits within 10%. `exp` is the exponent between the two largest sizes.

Times need more than one run a size. What else the machine does only adds to a time, so of the runs of one size the least
time is taken (bytes are averaged), and two fits within 2% of each other count as alike (counts: 0.2%). The tool says so
when a size has one run only:

```
for i in 1 2 3 4 5; do for n in 1000 2000 4000 8000 16000 32000; do
  NFCXX_PROFILE=p.prof ./prog $n        # built with --profile
  prof2sql p.prof DB --size $n
done; done
complexity DB
```

Checked on a program with functions of known growth on a 4-core VM (constant, linear, binary search, `qsort`, insertion sort,
a triple loop, `malloc`/`free`; sizes 1000 to 32000):

- **One run a size** (400 resamples of 15 sweeps): the verdict was `none` for the linear function in about half and for the
  constant one in over a third, and a constant function was sometimes `n^3`.
- **The least of five runs**: the resamples named every one of them right. Real sweeps are a little worse than resamples of
  interleaved ones: a constant function can come out `1|log n`, and a linear one `none` once in some tens of sweeps.
- **The mean of five runs** was worse than the least: one slow run in five is enough to make a linear function `n|n log n`.
- **A busy machine** (8 busy loops on 4 cores): a function that runs longer than a time slice is interrupted in every run
  (the time is wall time) and reads `none`. No wrong class was seen, only `none`. `tests/prof/complexity.sh` therefore
  checks the rules on a database written by hand and no real time.

**Other rules tried, and why the fit is unchanged.** A second program (two constant functions, 200 binary searches, linear,
`qsort`, insertion sort, a triple loop; sizes 1000 to 32000) was run for 100 sweeps idle and 30 under 8 busy loops, and each
rule was scored on 2000 draws of five runs a size. A verdict is wrong when it names a class (one or two) without the
source's; the table leaves out `none`.

| Rule | idle: exact / wrong | busy: exact / wrong |
| --- | --- | --- |
| least of the runs, 2% floor (the tool) | 71% / 17% | 32% / 15% |
| median | 65% / 19% | 32% / 18% |
| mean of the two least | 71% / 20% | 35% / 17% |
| least, floor from the runs' spread | 73% / 16% | 40% / 15% |
| least, 5% floor | 75% / 16% | 41% / 15% |

Most of the wrong verdicts are two functions (`main`, and `malloc`/`free` of one size) whose time did grow with the size,
though their source suggests one class: it is the inputs run that are described. The two higher floors score better on this
program only because it has nothing that grows slowly. On `a + bn` with the idle run's noise, growing 10% over the 32x
range, the share of confident `1` verdicts is 1% with the 2% floor, 12% with the spread's and 87% with 5% (growing 5%: 22%,
41%, 99%). Either change trades a doubtful verdict for a confident wrong one, so neither was made. Under load, raising the
`none` limit with the spread did give fewer `none` (37% to 23%) but names a class for times that are mostly preemption; it
was not taken either. A busy machine is fixed by an idle one, not by the fit.

Limits:

- It describes the inputs run, not the worst case, and needs at least 4 sizes; under a range of 8x it warns.
- One size variable: sweep one of two independent sizes (rows, edges) at a time.
- Every run in the database with a size is used, so keep one program's sweep to a database, or name the runs.
- A sum of terms is named by the one that fits, and a small higher term can hide at small sizes.
- Time is noisy (above), and short sites are mostly the hooks' own cost.

## Roofline proxy (implemented)

Without the bytes, `tools/prof/model.c` (test: `tests/prof/model.sh`) applies the roofline per site, with proxies because no hardware counters
exist here: work is callgrind's self instructions (`sites.self_instructions`), traffic is the bytes the site requested from the
heap (`sites.alloc_bytes`), the peak is the machine record's peak instruction rate (an older record: the clock times one
instruction per cycle), and the bandwidth is the memory's. The cache roofs are not used: allocated bytes do not say where the
accesses went. These figures need a profile taken with `NFCXX_PROFILE_BENCH=1`; without them the tool says so. A site with no heap traffic is reported as compute-bound; its efficiency is therefore against the peak.

Limits: allocated bytes are not memory traffic (a site can stream a buffer it did not allocate, or allocate and not touch it),
a real function seldom reaches the peak rate, and a short site's self time is dominated by the profiler's own overhead, so its
efficiency is not meaningful. The output is an estimate to rank sites, not a measurement.
