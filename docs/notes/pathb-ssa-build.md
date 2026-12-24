# Path B SSA build driver (opt-in)

`scripts/pathb-ssa-build` runs the whole Path B chain for one IR file and writes assembly:

    scripts/pathb-ssa-build [-o OUT.s] [--no-opt] FILE.ir

1. `scripts/pathb-ssa.rb` converts the IR to SSA (`docs/notes/pathb-ssa.md`).
2. `scripts/pathb-egraph.rb` optimizes the SSA (`docs/notes/pathb-egraph.md`). `--no-opt` skips this step.
3. `scripts/pathb-ssa-qbe.rb` emits QBE IL (`docs/notes/pathb-ssa-qbe.md`). The globals' data is emitted once, and each
   function is emitted on its own.
4. `tools/pathb-cg` ([pathb-cg.md](pathb-cg.md)), or the QBE that `--qbe`, `NFCXX_QBE` or `NFCXX_PATHB_CODEGEN=qbe` names, turns the IL into assembly. The assembly goes to `-o OUT.s`, or stdout.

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

`PATHB_SSA_TIMES=1` prints the wall time and the objects allocated of each phase on stderr, and the GC time and allocated
objects at the end (the output is unchanged). `PATHB_SSA_REFORM_CHECK=1` checks the forms the driver builds in place of a text read against that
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

### Fewer allocations (second round)

With the text reads gone the profile was flat: the reader's `String#scan` and the collector about a third of the run, the
rest many small helpers. Allocation profiles (stackprof `mode: :object`) showed where the objects came from; each change
below keeps the IL byte-identical (`compare.sh` over `tests/pathb-ir` and `tests/pathb-ssa/cases`, default and
`--no-opt`, and over copies of six of them made 32-bit, for the ILP32 renaming).

- The reader: a `StringScanner` with `skip_until(TOKEN_RE)` finds the matches `String#scan` found, with one string per
  token instead of two objects per match, and none for a parenthesis (half the tokens). Each distinct token becomes one
  atom, shared by all its uses (a frozen string, or one `Str`/`Ref`; nothing changes a token in place): a 2.4 MB module
  has 495,000 tokens and 5,300 distinct ones. `reform_x` gives the same atoms. Read IR 0.45 -> 0.24 s, 990,000 -> 390,000
  objects.
- Literal tests on bytes (`getbyte`, as the script worlds allow): `hex_literal?`/`int_literal?` (pathb-ssa.rb),
  `Qbe.all_digits?`, the e-graph's `digits_from`/`hex_literal?` made a string per character through `each_char`.
- `Qbe.symbol` once per name (frozen, in `Qbe::SYMBOLS`), and a name that needs no escape is returned without the
  per-character map (220,000 objects).
- Sets instead of arrays built per call: `%w[...]` inside a walker allocates an array per node (`uses_volatile?`,
  `eh_nothrow_line`, `fn_of`'s non-body heads, `linked_or_startup?`, the e-graph's CSE test and `apply_rules`); `PURE_OP`
  for `pure_rv?`. `linked_or_startup?` no longer copies the whole function (`drop(2)`) twice.
- Loops for the walks over every node (`scan_slot_uses`, `collect_symbol_refs`), the e-graph's `reverse_postorder`
  (a flat stack, not a pair per entry), `idoms` and `let_counts`; the phi placeholder pass leaves a line without one as it is.
- E-graph hash-consing: the fixed part of a node's key (op, type, literals) is made once per node and stands as a number
  (`stat_id`); with up to two kids the key is one integer (under 2**50) instead of `[op, type, literals, kids]`, whose
  strings were hashed again on every lookup; one memo lookup instead of `key?` and `[]`; the commutative rule reuses the
  node's fixed part. `block_inner`'s registers-before-the-block set is a copy of the register map, not a loop over it.

Ruby 3.3.6 without YJIT, `--il-only`, best of 5 on a shared 4-core machine (load about 2.5), seconds, before / after:

| phase | eh_libstdcxx_throw 2.4 MB | eval_order_calls 1.7 MB | bitfield 79 KB |
|---|---|---|---|
| load and options | 0.05 / 0.05 | 0.05 / 0.05 | 0.05 / 0.06 |
| read IR | 0.45 / 0.24 | 0.31 / 0.18 | 0.015 / 0.011 |
| live names | 0.07 / 0.05 | 0.04 / 0.02 | 0.002 / 0.002 |
| SSA convert | 0.31 / 0.27 | 0.10 / 0.09 | 0.03 / 0.03 |
| globals check | 0.05 / 0.03 | 0.04 / 0.03 | 0 / 0 |
| e-graph | 0.75 / 0.61 | 0.16 / 0.15 | 0.72 / 0.44 |
| prune | 0.03 / 0.02 | 0.01 / 0.01 | 0.003 / 0.002 |
| QBE module context | 0.07 / 0.06 | 0.03 / 0.02 | 0.008 / 0.007 |
| QBE function emit | 0.26 / 0.15 | 0.08 / 0.04 | 0.03 / 0.03 |
| total | 2.08 / 1.54 (1.35x) | 0.86 / 0.60 (1.43x) | 0.88 / 0.58 (1.53x) |
| of which GC | 0.38 / 0.18 | 0.19 / 0.09 | 0.08 / 0.06 |
| objects allocated | 3.94 M / 2.03 M | 1.76 M / 0.81 M | 1.31 M / 0.71 M |
| GC runs (major) | 167 (15) / 66 (10) | 129 (11) / 37 (8) | 55 (7) / 50 (9) |

What is left is flat: in a large module the e-graph (saturation, the per-block congruence rebuild, verify twice per
function), the conversion, the reader's token loop (about 0.21 s for 495,000 tokens, of which 0.13 s is the regex), and
`reform`'s copy of the converted and optimized forms (about 4%: it builds new arrays so that nothing is shared with the
converter's or optimizer's state). In a small module it is the e-graph's saturation (`apply_rules`, `rebuild`, the
interval and known-bits steps). pathb-ssa.rb, pathb-egraph.rb and pathb-ssa-qbe.rb still run in the script worlds and
the native mrbbc build (`tests/pathb-ssa/run.sh` with the rebuilt `build/mrbbc-scripts/pathb-ssa`, `tests/mrb-mrbbc`).

### The compiled helper on a large module

`PATHB_SSA_TIMES=wall` prints the phases of the compiled helper too (without the collector's counts, which it does not have). For the
20.8 MB of optimized IR of `nfcast_nodes.cpp`, as one module, byte-identical assembly:

| | Time | Peak memory |
|---|---:|---:|
| before | 11.4 s | 665 MB |
| a byte loop for the reader; each form is dropped after its last use | 9.5 s | 308 MB |
| core constants read once (`scripts/nfcxx-mrbbc-core-consts.txt`) | 9.1 s | about the same |

- `read_bytes` reads the text with `getbyte` and looks a token of at most 7 bytes up by the number its bytes make, with no String. A text
  with a token that `TOKEN_RE` treats specially goes to the regex (`scan_forms`). It is faster under CRuby too (0.86 to 0.69 s for 8 MB).
- `convert_module` cuts a function's form to its name once it is converted, and the e-graph pass drops each converted function.

What is left: the e-graph 3.4 s, the conversion 2.2 s, the emitter 1.9 s, the reader 0.8 s. The first three still walk nested Arrays.

### The e-graph on flat arrays

The first part of moving this stage to flat arrays (as `pathb-ir-flat.rb` did for the IR passes): the graph itself, in
`PathbEgraph::Optimizer`. The functions are nested forms still, before and after it.

- A node and the class made with it have one number, and each of their properties is an array with that index (`@nop`, `@nk0`,
  `@cval`, `@ivlo`...). An operator and a type are numbers too (`OP_IDS`, `TYPE_IDS`), so a rule compares numbers where it compared
  strings or printed two types, and the ranges of operators say which rules a node has.
- A class's nodes are a list through `@mnext`: a merge links two lists, and undoing it cuts the link. The undo trail is one array of
  integers, four to an entry. The end of a scope sets the node count back; a new node sets all of its properties.
- Interval and known-bits queries leave their answer in two instance variables, not in a new pair.
- What a join needs of its predecessors is one table for each (`snapshot_pred`), not five hashes.

The passes after the graph no longer repeat work: `apply_subst` returns when nothing was replaced since its last run, phi arguments
are only pruned after an edge went away, dead phis are found with no hash for each instruction, and a loop's body is a set.

Seconds in the compiled helper, before / after, for three of 40 parts of `sqlite3.c` (byte-identical IL for all 40, and for 12 parts of
`nfcast_nodes.cpp`):

| | part 0 | part 13 | part 30 |
|---|---:|---:|---:|
| e-graph | 0.56 / 0.34 | 0.45 / 0.30 | 0.70 / 0.39 |
| the stage without QBE | 1.15 / 0.89 | 0.71 / 0.59 | 1.25 / 0.92 |

What is left there is walks over the forms.

### The converter and the emitter

The functions are nested forms still, but no phase copies them any more, and what a phase knows about a function is in arrays.

- **No forms between the phases.** `Converter#parts` gives the e-graph the converter's own blocks (`optimize_converted` in
  `pathb-ssa-build`), and `emitter_form` puts the optimized blocks' instructions into the emitter's form as they are. Before, each
  function was made into a form and copied token by token twice (`reform`). Each function is optimized right after its conversion.
  The Rust route's extensions (`pathb-function-cache.rb`, `pathb-ssa-parallel.rb`) take the forms between the two phases: they set
  `$ssa_form_hooks`, and the driver then works as before. `PATHB_SSA_REFORM_CHECK=1` compares both ways with the text.
- **The converter** numbers its variables (the registers a `set` assigns, then the promoted slots). The renaming stacks, the phis, the
  dominator tree and the frontiers are arrays by variable or block. A form in which the renaming replaces nothing is used as it is, not
  copied. The renaming walk numbers the blocks as it enters and leaves them, so `verify` tests dominance with two comparisons, not a walk
  up the tree. A slot is looked up by its quoted name, with no string made for each use.
- **The emitter** walks a function once for all the questions about the whole of it (`scan_form`: `FnFacts` and `ModuleFacts`): its
  direct callees, the largest asm-block, exception tables, lifetimes, the module's volatile operations, address cells and wide
  constants. Each of these had a walk of its own, about ten. The facts are in the context's `:facts`, not in its `:link`, which the
  function cache takes into its keys.

Seconds in the compiled helper, before the e-graph's change / after it / now (the same parts, the IL byte-identical, also with `--asan`,
`--safe`, `--profile`, `--debug-lines`, `--pic`, `--no-pie` and for the other targets):

| | part 0 | part 13 | part 30 |
|---|---:|---:|---:|
| conversion | 0.18 / 0.18 / 0.09 | 0.10 / 0.10 / 0.07 | 0.32 / 0.31 / 0.17 |
| emitter (functions) | 0.13 / 0.15 / 0.10 | 0.10 / 0.12 / 0.06 | 0.18 / 0.17 / 0.10 |
| the stage without QBE | 1.15 / 0.90 / 0.66 | 0.71 / 0.56 / 0.42 | 1.25 / 0.97 / 0.63 |

The e-graph is again the largest phase (40% to 60%).

### QBE and the passes after the e-graph

Found with callgrind on the parts of a large module; the output is byte-identical (all modes and targets of the list above).

- **QBE** (the `3rd/qbe` branch): phi placement read the whole function again for each temporary, instruction selection cleared a table
  of all temporaries for each block, and liveness and spilling counted bitsets element by element. On the ILs of parts 0, 13 and 30 it
  takes 66, 26 and 54 ms, from 102, 29 and 73 ms, at `-O2`; `scripts/setup-qbe.sh` now builds it with `-O3`, which takes some more off.
- **The e-graph** does not rebuild when nothing was merged since the last rebuild, copies the facts of a predecessor by column and only
  for a join that reads them, and does not apply a fact again that the enclosing scope applied. The dominator tree is shared by the
  passes after it until `fold_control` changes an edge, and `dce` counts the reads once and follows the removed lets with a worklist.
- **A global's data** is made once: `check_global` keeps the line of a global that names no other one for `module_context` (not with
  `--safe` or `--asan`, which record objects as they go).
- **The mrbbc runtime**: the hash code of a string key of under 8 bytes makes no call of memcpy.

The stage without QBE, seconds before / after (best of 3, two rounds): part 0 0.74 / 0.62, part 13 0.46 / 0.41, part 30 0.72 / 0.63.
`nfcc -O2 -c sqlite3.c` (medians of 5 alternating runs, compiled helpers): 33.2 / 29.5 s CPU, 12.3 / 11.7 s wall.

Linking QBE and `qbe-as` into the helper would save little: a process start is about 1 ms, and `qbe-as` takes 4 to 9 ms a part.

To compare two builds of the code generator or helpers in place, keep the time of `build/pathb-cg/pathb-cg` (`touch -r`): it is an input of every helper's stamp, and
a newer one makes the driver run the Ruby scripts instead. `NFCXX_PATHB_CC_BACKEND=mrbbc` reports that.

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
