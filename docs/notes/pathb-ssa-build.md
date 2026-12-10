# Path B SSA build driver (opt-in)

`scripts/pathb-ssa-build` runs the whole Path B chain for one IR file and writes assembly:

    scripts/pathb-ssa-build [-o OUT.s] [--no-opt] FILE.ir

1. `scripts/pathb-ssa.rb` converts the IR to SSA (`docs/notes/pathb-ssa.md`).
2. `scripts/pathb-egraph.rb` optimizes the SSA (`docs/notes/pathb-egraph.md`). `--no-opt` skips this step.
3. `scripts/pathb-ssa-qbe.rb` emits QBE IL (`docs/notes/pathb-ssa-qbe.md`). The globals' data is emitted once, and each
   function is emitted on its own.
4. `build/qbe/qbe` (or `NFCXX_QBE`) assembles the IL. The assembly goes to `-o OUT.s`, or stdout.

The driver does not link. The caller links the assembly with the runtime it needs.

## Opt-in

Nothing calls the driver. The default Path B flow (`scripts/pathb-dump`, the `NFCXX_PATHB_MODE=ir` output, and the
existing harness and CI) does not use it, and is unchanged.

## Functions the emitter does not cover

A function outside the emitter's subset is not emitted. Its name and the reason go to stderr, the other functions are
still written, and the status is 3. The driver does not fall back to the Path B IL output for that function.
Callers of a function that was not emitted get an undefined symbol at link time. A status 3 output is therefore not a
complete program.

## Status

| status | meaning |
|---|---|
| 0 | every function emitted |
| 1 | error: conversion, optimization, or QBE failed (the message is on stderr) |
| 2 | usage |
| 3 | some functions not emitted; the names and reasons are on stderr, and the assembly has the rest |

## Test

    ruby tests/pathb-ssa-build/run.rb

It checks a covered case (`tests/pathb-ssa/cases/ternary_set.ir`) against its `.args` results after linking with a C
driver, a partial module (`tests/pathb-egraph/cases/memory_volatile.ir`: status 3, reason reported, the function absent),
and the usage status.

## Performance

`PATHB_SSA_TIMES=1` prints the wall time of each phase on stderr, and the GC time and allocated objects at the end (the
output is unchanged). `PATHB_SSA_REFORM_CHECK=1` checks the forms the driver builds in place of a text read against that
read (slow; for testing).

### Where the time went

Profiled with stackprof (wall mode) on the IR of `tests/cases/*.cpp` (`PATHB_KEEP=DIR NFCXX_PATH=b ./nfcxx FILE.cpp`).
In `eh_libstdcxx_throw` (1.4 MB of IR, 11 s) the time was in:

- reading text three times: the IR, the converted module as printed, and the optimized module as printed. The printed
  SSA is 4 to 5 times the IR (6.3 MB: 16,000 phis with up to a hundred arguments each, every one with its type), and
  `String#scan` with the objects it makes and the collections they caused took about a quarter of the run;
- `Converter#simplify` (21%): the removal of unused phis and lets counted every use in the function again after each round,
  and a function with long chains of phis took many rounds; its phi test printed every argument (`sx`) to compare them;
- walks over phi arguments elsewhere, each allocating: `map_atoms`, `subst_deep` and `subst_with` copied every form even
  when nothing in it changed; `replace_phis` in the e-graph printed the arguments as the converter did; the slot liveness
  of the landing pads walked every statement of every block in every round of its fixpoint;
- the collector: 20% of the run (15 million objects allocated).

### Changes (the output is byte-identical)

- No text is read back. `Converter#render_form` and `PathbEgraph.render_form` build the forms their `render` prints, and
  the driver's `reform` turns them into what `read_forms` gives for that text (integers as digits, `(const ...)`
  normalised, ILP32 `long` renamed, every token a new object); a token that would not read back as itself sends that form
  through the text as before. The module is read once.
- `Converter#simplify` removes unused phis and lets with a worklist over the use counts (the same fixpoint); the phi test
  compares the arguments without printing them unless it has to (`one_operand?`).
- The walkers return the form itself when nothing in it is replaced, and handle string leaves in the loop.
- Slot liveness summarises each block once (the slots it reads before writing, and those it writes).
- The driver enables YJIT when the Ruby has it (3.3 or later; `PATHB_SSA_NO_YJIT=1` to keep the interpreter).
- Fixed on the way: a function that failed verification made the driver crash (`VerifyFailed` was not defined); it now
  exits with status 1 and the message, as for the other conversion errors.

### Before and after

Ruby 3.3.6 (the repository's, without YJIT), best of 3 on a shared 4-core machine, seconds:

| phase | eh_libstdcxx_throw 1.4 MB | eh_exception_ptr 1.0 MB | eval_order_calls 0.65 MB | qbe_atomics 81 KB |
|---|---|---|---|---|
| start (load the scripts) | 0.06 / 0.06 | 0.06 / 0.05 | 0.06 / 0.05 | 0.05 / 0.05 |
| read IR | 0.27 / 0.29 | 0.18 / 0.18 | 0.12 / 0.11 | 0.02 / 0.02 |
| SSA conversion (after: with the forms built) | 3.89 / 2.03 | 0.95 / 0.46 | 0.23 / 0.17 | 0.07 / 0.05 |
| read the SSA text | 1.74 / - | 0.11 / - | 0.06 / - | 0.01 / - |
| e-graph (after: with the forms built) | 3.19 / 2.28 | 0.89 / 0.82 | 0.32 / 0.35 | 0.16 / 0.16 |
| read the optimized text | 0.18 / - | 0.13 / - | 0.06 / - | 0.01 / - |
| QBE emitter (module and functions) | 0.42 / 0.39 | 0.34 / 0.31 | 0.15 / 0.12 | 0.01 / 0.02 |
| QBE (the process) | 0.14 / 0.18 | 0.16 / 0.16 | 0.04 / 0.04 | 0.01 / 0.01 |
| whole run | 10.7 / 5.5 (1.9x) | 3.2 / 2.3 (1.4x) | 1.32 / 1.04 (1.3x) | 0.44 / 0.41 |

Allocated objects in `eh_libstdcxx_throw`: 15.2 million before, 6.3 million after; the collector still takes about 15%
(`RUBY_GC_*` settings did not reduce it measurably). Small modules (under 100 KB) are unchanged: their time is the e-graph's
per-block saturation and the 0.05 s start.

YJIT: the Ruby 3.3.6 here is built without it (no Rust at its build). Ruby 3.1.6 with `--yjit` (3.1 has no
`RubyVM::YJIT.enable`, so the driver's switch does not apply there) takes `eh_libstdcxx_throw` from 6.5 to 4.5 s and
`eval_order_calls` from 1.31 to 1.10 s with the new code; the YJIT of 3.3 is usually faster than 3.1's. A Ruby 3.3 built
with YJIT would get it with no flag.

The check: `bash tests/pathb-ssa-build/compare.sh REV IR_OR_DIR...` runs the driver of revision REV and the working tree's
on each IR file, with the default options and with `--no-opt`, and compares the IL, the assembly, stderr and the status.
For this change: the 66 IR files of `tests/cases/*.cpp` that nfcxx compiles, and a 32-bit one, identical.

### A C port (estimate)

The hottest phase is now the e-graph pass (2.3 of 5.5 s in `eh_libstdcxx_throw`, about 40% of a small module's time),
then the SSA conversion (2.0 s). Both walk nested arrays of strings and look strings up in hashes: CRuby spends about
0.3 to 1 microsecond per node visited, C with interned names and flat arrays 10 to 20 ns, so 30 to 100 times less per
phase. Estimates for `eh_libstdcxx_throw`:

- the e-graph alone in C: it needs the SSA as text in and out (a C reader and printer: some tens of ms for 6 MB) and the
  Ruby read of its output back (0.2 to 0.3 s): about 5.5 - 2.3 + 0.4, so 3.5 s (1.5x);
- the conversion and the e-graph in C, from the IR to optimized SSA: the Ruby emitter (0.4 s), its read of the optimized
  module and the start remain: about 1 s (5x from now, 10x from before);
- the whole driver in C (reader, converter, e-graph, emitter): 0.1 to 0.2 s, the order of qbemir's own compile time.
