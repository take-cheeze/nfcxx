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

bc2cpp reads these files for its cold method list: `bc2cpp/scripts/bc2cpp/cold_list_from_ir.rb` lists the compiled methods
of the generated sources that a profiled run never entered (or entered at most N times), for COLD_COMPACT
(`bc2cpp/tools/bc2cpp/cold_compact.rb`). It reads lines, not only `fn=` names, because Path B inlines one method's body into
another's, and it skips the line-table artifacts it met: a function's first instructions carry the line of the code before
it, and the code of a lambda with parameters (or of a line that opens or closes a function or lambda) the line of the first
like it in the unit.

## Bytes loaded and stored

`NFCXX_PROFILE_IR_BYTES=1`, read at start-up with `NFCXX_PROFILE_IR`, adds five events to the file, per function and line:

```
NFCXX_PROFILE_IR=prog.cg NFCXX_PROFILE_IR_BYTES=1 ./prog
callgrind_annotate prog.cg      # events: Ir Dlb Dsb Slb Ssb Du
```

| Event | Meaning |
| --- | --- |
| `Dlb`, `Dsb` | bytes loaded and stored, other than through `%rsp` and `%rbp` |
| `Slb`, `Ssb` | bytes loaded and stored through `%rsp` and `%rbp`: spills, saved registers, return addresses |
| `Du` | accesses whose size the rewriter does not know (an unknown mnemonic, a `rep` string instruction); not in the bytes |

The program needs no rebuild, only a build with `--profile-ir`. The rewriter decodes each instruction's explicit memory operand
and records bytes per segment, so the block counters give the totals and counting costs nothing more. The one addition at run
time is for a direct call of `memcpy`, `memmove`, `mempcpy` or `memset`: its size (`%rdx`) is added to a counter of its own
before the call.

What the figures are, and are not:

- They are the bytes the instructions move between registers and memory. They are **not** cache or DRAM traffic: a loop over a
  small array touches many bytes and fetches few, and a sparse stride fetches whole lines.
- They are what the compiled code does, not what the source says. A constant reloaded from the constant pool on every iteration
  is a load (`saxpy` with a constant factor, inlined, loads 12 bytes an element, not 8).
- A local array addressed directly off `%rbp` counts as stack; reached through another register, it does not.
- Code that was not compiled with `--profile-ir` counts nothing, as for `Ir`: libc (other than the sizes of the four calls
  above, made directly; not `memcmp`, `strcpy` or `read`) and the C++ library.
- The bytes are self costs. The estimated inclusive costs of calls are for `Ir` only.

### Into SQLite

`tools/prof/prof2sql.c` imports the file, with or without the byte events, into
`ir_lines(run_id, object, file, function, line, instructions, load_bytes, store_bytes, stack_load_bytes, stack_store_bytes,
unsized, jit_instructions, tier_passes)`; the byte columns are NULL without the events, and the last two are nfcast's
(docs/notes/ast.md, "Counts per line"). Self costs only.

```
prof2sql prog.cg DB             # a run of its own
prof2sql prog.prof DB prog.cg   # added to the run of a --profile profile
sqlite3 DB 'SELECT file, line, SUM(load_bytes + store_bytes) b FROM ir_lines WHERE run_id = 1 GROUP BY 1, 2 ORDER BY b DESC'
```

With a profile, nothing checks that the two files are of the same program or input: that is the caller's to arrange. The rows
are not joined to `sites` (a line's function is a demangled name, a site is an address).

`tests/profile-ir/bytes.c` checks sum, `saxpy`, matrix multiply, a byte fill and the bulk calls against counts worked out by
hand, in the clone, always, cold and gated modes, and against cachegrind's accesses times their width when valgrind is installed.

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
4. **Tables.** The counters (`.bss`; with tls storage, also `.tbss`), the flag that gates them, the string table, the per-line instruction counts and the
   calls and bytes (`.rodata.nfcxx_ir`) and a descriptor (`.data`) go into the object, with an `.init_array` entry that passes the
   descriptor to `__nfcxx_ir_register`, and a `.fini_array` entry that passes it to `__nfcxx_ir_unregister`.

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

### Cost of the byte events

`NFCXX_PROFILE_IR_BYTES=1` changes what the program writes, not what it runs: the variable is read at start-up and used when
the file is written. Kernel times in seconds (`--profile-ir`, clone, tls), best of 15 runs with the median in brackets, the
variants taken in turn. Measured later than the tables above, on a 4-vCPU VM that was running other builds (load 4 to 8), so
compare within a row only: medians are up to 8% above the best run here (up to 16% for `bytes` on k_bulk), and differences
under about 3% between best runs are noise. `k_calls` is `fib(37)`; `k_bulk` is a loop of 16-byte `memcpy` calls of a size
not known at compile time (81.9 million calls).

| kernel | no --profile-ir | built with it, off | counting | counting, BYTES=1 |
| --- | ---: | ---: | ---: | ---: |
| k_int | 0.416 (0.424) | 0.411 (0.421) | 0.415 (0.421) | 0.416 (0.436) |
| k_float | 0.055 (0.057) | 0.053 (0.055) | 0.066 (0.069) | 0.067 (0.069) |
| k_branchy | 0.359 (0.387) | 0.359 (0.369) | 0.455 (0.478) | 0.456 (0.471) |
| k_calls | 0.148 (0.153) | 0.151 (0.155) | 0.166 (0.173) | 0.170 (0.176) |
| k_bulk | 0.118 (0.123) | 0.118 (0.126) | 0.168 (0.176) | 0.172 (0.192) |

Instructions for the whole run (`valgrind --tool=cachegrind --cache-sim=no`; no run-to-run noise to speak of), millions:

| kernel | no --profile-ir | built with it, off | counting | counting, BYTES=1 |
| --- | ---: | ---: | ---: | ---: |
| k_int | 4326.63 | 4326.66 | 4525.59 | 4525.66 |
| k_float | 985.18 | 985.23 | 1151.51 | 1151.61 |
| k_branchy | 9668.02 | 9668.08 | 10653.47 | 10653.54 |
| k_calls | 1172.91 | 1329.29 | 1722.28 | 1722.34 |
| k_bulk | 2868.10 | 2868.22 | 3116.25 | 3116.33 |

The byte events add 70,000 to 100,000 instructions per run, the writing of the longer file at exit.

What byte counting does add at run time is the counter of a bulk call, an add of `%rdx` before each direct `memcpy`,
`memmove`, `mempcpy` or `memset`. It runs whenever the block counters do, with or without the variable. On k_bulk, built once
more with that counter left out of the rewriter: one instruction per call (3116 against 3034 million) and 0.134 to 0.178 s
(best of 25), about half a nanosecond a call. This is close to the worst case: short copies in a tight loop, with the counter
carried from one iteration to the next through memory.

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

### Counter storage

`--profile-ir=MODE,STORAGE` (or `--profile-ir=STORAGE`, mode clone) says where the counters live:

- **tls** (the default in an executable): each thread has its own counters, in its static TLS block; the update is
  `addq $1, %fs:__nfcxx_ir_tcnt@tpoff+8*N` (local-exec: one instruction, as global's, with an `%fs` prefix). No update is lost
  and threads do not share cache lines. The runtime wraps `pthread_create` (the link exports it, so the libraries' calls reach
  it too): a new thread records where its counters are before its start routine runs, and adds them to the totals when it exits
  (a `pthread_key` destructor); the threads still running when the file is written are added then. A thread made without
  `pthread_create` (a raw `clone`) counts into a block nobody reads. Local-exec works in executables only, so `--pic` (a shared
  object) refuses tls and defaults to global.
- **global**: `addq $1, .Lnfcxx_ir_cnt+8*N(%rip)`, one array per object. Two threads in one block at once can lose an update,
  and threads running the same code bounce the counters' cache lines between cores.
- **atomic**: `lock addq` on the global array. Exact, but a locked read-modify-write per block (about 20 cycles here), and
  contended between threads.

Seconds, best of seven, clone mode, counting on (off, all three run as clone off above); `k_mt` is k_branchy's loop in four
threads over separate arrays (4 vCPUs), timed around the threads:

| kernel | no counters | global | tls | atomic |
| --- | ---: | ---: | ---: | ---: |
| k_int | 0.555 | 0.582 | 0.563 | 1.73 |
| k_float | 0.076 | 0.189 | 0.131 | 1.08 |
| k_branchy | 0.571 | 0.804 | 0.701 | 6.97 |
| k_calls | 0.200 | 0.221 | 0.226 | 2.21 |
| k_mt (4 threads) | 0.206 | 1.665 | 0.308 | 20.8 |

So per-thread counters cost nothing over globals in one thread (they came out faster on k_float and k_branchy; the cause was
not tracked down, the counters' addresses are the only difference), and in four threads they are 5.4 times faster than
globals, which also lost 63% of `step`'s counts there (3.55 of 9.67 billion Ir; tls and atomic count 9.67 billion).
`tests/profile-ir/mt.c` has eight threads in one loop: tls and atomic agree with callgrind; global lost 64% here.

### Processes and shared objects

- **One file per process.** Every object linked with `--profile-ir` carries a copy of the runtime (the program and each
  `-shared` library); they share one state, the one `dlsym(RTLD_DEFAULT, "__nfcxx_ir_state")` finds (the program's: the link
  exports it), so a program and its libraries write one file, with an `ob=` per object.
- **dlclose.** An object's `.fini_array` entry calls `__nfcxx_ir_unregister`, which copies its counts and tables before it is
  unmapped: a plugin closed before exit is still in the file.
- **fork.** The child starts from zero counts, with only the forking thread, and writes its own file: `%p` in the name is its
  process id, or `.PID` is appended to a name without `%p`.
- A local function (`static`) is told apart from one of the same name in another object (its key includes the object).

So the start-up switch costs almost nothing when it is off, if it is tested once per call rather than once per block; what
the counting itself costs is the memory update per block.

The nfcast JIT's loops can join the file: a program built with `--profile-ir` that runs nfcast with `--jit` registers each
compiled loop with this runtime, with counters of the same kind in the loop's machine code (docs/notes/ast.md, "JIT counts").

Not done, and what it would give:

- Fewer counters: the counts of some segments follow from others (a segment's entries are the sum of its predecessors' exits;
  Knuth's spanning-tree placement, as gcov does). A loop still needs one update per iteration.
- A counter in a register across a loop removes the memory dependency, but QBE allocates every register (r11 included), so it
  needs QBE's cooperation, not a rewrite of its output.
- tls counters in shared objects: they would need initial-exec (`movq x@gottpoff(%rip), %r; addq $1, %fs:(%r)` needs a free
  register, which QBE's output does not leave) or the general-dynamic model (a call per update). They count in globals.
- An instrumented shared object opened with `dlopen` by a program that is not instrumented: the runtime's `atexit` handler is
  in that object, so the file is written when it is closed, without the objects loaded after.
- x86-64 only, Path B's SSA route (QBE's amd64 output).
