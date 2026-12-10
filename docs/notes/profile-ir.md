# --profile-ir: block counters for instruction counts per source line

`./nfcxx --profile-ir` builds a program whose Path B units count the instructions they retire, per function and per source
line, and write the counts in callgrind's format at exit. It is the compiled counterpart of nfcgrind
(`docs/notes/nfcgrind.md`), which gets the same counts by single-stepping and is some 4,000 times slower per instruction than
callgrind; the counters run at native speed with the counting off and at 1.0 to 2.7 times the native time with it on.

```
./nfcxx --profile-ir prog.cpp -o prog
./prog                                  # counting off: nothing written
NFCXX_PROFILE_IR=prog.%p.cg ./prog      # counting on; %p is the process id
callgrind_annotate --inclusive=yes prog.1234.cg    # or KCachegrind
```

`--profile-ir` is also accepted by `-c`: link the objects with `--profile-ir` to get the runtime. An object linked without it runs
with its counters off (the runtime is a weak reference). The gcc backend has no counters: `--backend=gcc --profile-ir` is
refused, and so is the gcc fallback of a default build whose Path B compile failed.

## How

`scripts/pathb-cc.rb --profile-ir` turns the line table on (as `-g` does) and passes QBE's assembly through
`scripts/pathb-ircount.rb` before it is assembled:

1. **Segments.** Each function QBE wrote (a `NAME:` label up to `/* end function NAME */`) is cut where control can enter or
   leave other than by falling to the next instruction: at a label, after a call (a call that does not return, a throw or a
   longjmp, must not count what follows it), after a conditional jump, after a jump or return. Every instruction of a segment
   runs once each time the segment is entered, so one counter per segment counts all of them.
2. **Lines, from the debug info.** The `.loc FILE LINE` and `.file N "PATH"` directives are read in text order per section, as
   the assembler builds the line table from them, so an instruction gets the line a debugger (and callgrind, and nfcgrind) gives
   it. For each segment the rewriter records, per (function, file, line), how many of its instructions have that line, and the
   direct calls and tail jumps it makes.
3. **Counters.** `addq $1, .Lnfcxx_ir_cnt+8*N(%rip)` before the segment's first instruction (after an `endbr64`, which must
   stay first). The update writes the flags; QBE computes the flags a jump tests within the jump's block, so they are dead at
   every segment start. A segment that starts by reading the flags (`jcc`, `setcc`, `cmovcc`, `adc`, `sbb`, ...) would contradict
   that: its function is left uncounted with a warning (`tests/profile-ir/flags.s`).
4. **Tables.** The counters (`.bss`), the flag that gates them, the string table, the per-line instruction counts and the
   calls (`.rodata.nfcxx_ir`) and a descriptor (`.data`) go into the object, with an `.init_array` entry that passes the
   descriptor to `__nfcxx_ir_register`.

`lib/prof/nfcxx_ir.c` is the runtime, compiled by Path B without counters. The first registration reads `NFCXX_PROFILE_IR`
(this is the start-up configuration). When it names a file, each object's flag is set as it registers and an `atexit` handler
writes the file: `Ir = count x instructions` per line, and per call site `calls=N` with an inclusive cost.

### Inclusive costs are estimates

The counters know how often each call site ran, not how many instructions ran under each call. The runtime estimates the
inclusive cost as gprof does: a callee's cost (its own Ir and its callees', recursively) is shared among the calls into it by
their counts. A recursive cycle (Tarjan's strongly connected components) is taken as one function: calls inside it carry no
inclusive cost, and calls into it from outside share the whole cycle's cost. So `callgrind_annotate --inclusive=yes` gives
`main` and `fib` exact totals for `tests/nfcgrind/prog.c`, but a function called from two places with different arguments
gets the same cost per call at both. Code that was not compiled with `--profile-ir` (libc, the C++ library) counts nothing,
so calls into it have no inclusive cost, and indirect calls (function pointers, virtual calls) have no call record.

### Agreement with callgrind and nfcgrind

`tests/profile-ir/run.sh` compares the counts of `tests/nfcgrind/prog.c` (recursion, a loop, a signal handler, threads) and
`tests/nfcgrind/eh.cpp` (exceptions through three frames) with nfcgrind and callgrind on an uninstrumented `./nfcxx -g`
build of the same source: functions and lines agree exactly, and every counter mode gives the same counts. One difference
is expected and skipped there: where execution falls through into a loop head aligned by `.p2align`, the assembler's padding
`nop` runs, and callgrind and nfcgrind count it at the line before (2 Ir on `prog.c:16`, 1 on `eh.cpp:18`). The counters count
the instructions QBE wrote; the padding's size is not known before assembly, and the counters change it anyway.

## Cost

The kernels of `tests/bench/backend` and a call-heavy one (`fib(37)`), built by Path B, best of nine runs, seconds, on this
container (4-vCPU Xeon VM at 2.1 GHz; run-to-run noise is about 5%):

| kernel | no counters | gated off | gated on | cold off | cold on | clone off | clone on | always | 8-byte nop |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| k_int (table lookups, long dependency chain) | 0.548 | 0.550 | 0.540 | 0.555 | 0.571 | 0.558 | 0.559 | 0.571 | 0.570 |
| k_float (short loop body) | 0.074 | 0.115 | 0.220 | 0.091 | 0.228 | 0.078 | 0.198 | 0.188 | 0.074 |
| k_branchy (5 blocks an iteration) | 0.553 | 0.939 | 0.916 | 0.723 | 1.564 | 0.630 | 0.834 | 0.813 | 0.618 |
| k_calls (fib, short blocks) | 0.195 | 0.318 | 0.241 | 0.202 | 0.445 | 0.206 | 0.242 | 0.217 | 0.189 |

Against callgrind on the same kernels (the program's own TIME for its kernel; the uninstrumented build under
`valgrind --tool=callgrind`):

| kernel | no counters | --profile-ir, counting | callgrind | callgrind / --profile-ir |
| --- | ---: | ---: | ---: | ---: |
| k_int | 0.548 | 0.559 | 4.37 | 7.8x |
| k_float | 0.074 | 0.198 | 3.13 | 16x |
| k_branchy | 0.553 | 0.834 | 16.1 | 19x |
| k_calls | 0.195 | 0.242 | 8.03 | 33x |

The counts on these runs (0.98 to 9.7 billion Ir) agree with callgrind's but for the alignment padding: one `nop` per call of
`crcish`, `saxpy` and `step` (3,000, 40,000 and 20,000 Ir of 4.3, 0.98 and 9.7 billion), where the call falls through into its
aligned loop head; `fib` agrees exactly. Callgrind still counts what `--profile-ir` cannot: libc and every other uncompiled
object, exact inclusive costs, and cache or branch simulation when asked.

The modes (`--profile-ir=MODE`):

- **always**: the update alone; it counts whether a file is written or not. 1.0x to 2.5x. The cost is the update's
  read-modify-write of memory: in a short loop the same counter is incremented every iteration, a dependency through memory
  (store forwarding, about 5 cycles), which bounds the loop (k_float). Where the loop already waits on loads (k_int), it hides.
- **gated**: `cmpb $0, flag; je skip; addq`. Off it costs nearly as much as counting (k_branchy 1.70x off), and it can cost
  more than counting (k_calls): the jump over the update is a taken branch in every block.
- **cold**: `cmpb $0, flag; jne stub`, the update in an out-of-line stub that jumps back. Off, the branch falls through:
  1.0x to 1.3x. On, two taken jumps a block: the slowest when counting.
- **clone** (the default): the function as QBE wrote it, and a counted copy `NAME.nfcxx_ir`; the original tests the flag once at
  entry and jumps to the copy. Off: 1.0x to 1.14x, two instructions a call (the k_branchy figure is mostly layout and noise:
  its `step` runs 20,000 times). On: as always. The text is about 2.4 times larger (k_branchy: 686 bytes, 1652 with clone,
  1506 with cold, 948 with always), plus 1 to 1.5 KB of tables per object. A function with an indirect jump (its jump table
  names the original's labels) is counted with cold instead.
- **nop**: an 8-byte nop where the update would be, counting nothing: what the code size of the updates costs by itself
  (within the noise but for k_branchy, 1.1x). For measurement only.

So the start-up switch costs almost nothing when it is off, if it is tested once per call rather than once per block; what
the counting itself costs is the memory update per block.

Not done, and what it would give:

- Fewer counters: the counts of some segments follow from others (a segment's entries are the sum of its predecessors' exits;
  Knuth's spanning-tree placement, as gcov does). A loop still needs one update per iteration.
- A counter in a register across a loop removes the memory dependency, but QBE allocates every register (r11 included), so it
  needs QBE's cooperation, not a rewrite of its output.
- Atomic updates for threads: the counters are plain `addq`; two threads in the same segment at once can lose an update
  (`lock addq` is some 20 cycles).
- Shared objects: each `-shared` object linked with `--profile-ir` gets its own copy of the runtime, so a program and its
  library would write the same file. One counted object per process for now.
- `fork`: the child inherits the parent's counts and writes its own file (use `%p`).
- x86-64 only, Path B's SSA route (QBE's amd64 output).
