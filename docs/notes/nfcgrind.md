# nfcgrind: callgrind-style instruction counts from debug info

`tools/prof/nfcgrind.c` counts the instructions a program retires, per function and per source line, and writes them in
callgrind's format, without valgrind. The source lines come from the program's DWARF line table, so any build with `-g`
works: `./nfcxx -g` on Path B (the IR's `(loc ...)` statements become QBE's `dbgloc` and the assembler's `.loc`), the gcc
backend, or a plain gcc or clang build.

```
gcc -std=c11 -O2 tools/prof/nfcgrind.c -lstdc++ -o build/nfcgrind/nfcgrind
./nfcxx -g prog.cpp -o prog
build/nfcgrind/nfcgrind --collect-from=main --annotate -o prog.cg ./prog ARGS
callgrind_annotate prog.cg      # or KCachegrind
```

| Option | Effect |
| --- | --- |
| `-o OUT` | the output file (default `nfcgrind.out.PID`) |
| `--collect-from=FUNC` | run at full speed up to the first call of FUNC (a function of the program's own symbol table) and count from there |
| `--dump-instr` | positions `instr line`: one cost line per instruction address, as callgrind's `--dump-instr=yes` |
| `--report=N` | print the N most expensive functions (self Ir, inclusive Ir, calls) and lines to stderr |
| `--annotate` | `--report` plus the counted lines of each readable source file, with three lines of context |

The exit status is the program's (128 + the signal when a signal ended it).

## How it counts

The program runs under ptrace and is single-stepped (`PTRACE_SINGLESTEP`), every thread (`PTRACE_O_TRACECLONE`), across
`exec`. Each stop retires one instruction, counted at its address; the dynamic loader, libc and every other object are
counted as callgrind counts them. A `rep` string instruction counts once per iteration, as in callgrind. The final
`exit_group` is counted at the exit stop (`PTRACE_O_TRACEEXIT`). A signal for the program is delivered on the next step,
and the stop at the handler's first instruction counts nothing.

Each new address is described once and cached:

- its object: the mapping in `/proc/PID/maps` (re-read when an address falls outside the known ones, so `dlopen`ed code
  is found), with the load bias from the `PT_LOAD` that the mapping's file offset falls in;
- its function: the last `STT_FUNC` or `STT_GNU_IFUNC` symbol at or below it in `.symtab` and `.dynsym` (global names win
  among aliases), demangled by libstdc++'s `__cxa_demangle`. PLT entries are named `NAME@plt` from `.rela.plt`
  (`.plt.sec`, or `.plt` after its resolver entry). An address no symbol covers is `0xOFFSET[object]`;
- its line: the last row at or below it in `.debug_line` (DWARF 2 to 5; the v5 directory and file tables with
  `DW_FORM_string`, `line_strp`, `strp`, the `data` forms and `block`), unless that row ends a sequence. An object with no
  line table is looked up in `/usr/lib/debug/.build-id/xx/rest.debug`. Compressed debug sections
  (`SHF_COMPRESSED`) are not read: such an object has functions but no lines.

The instruction itself is decoded only as far as call (`E8`, `FF /2`) or return (`C3`, `C2`), after the legacy and REX
prefixes.

### Calls

A shadow stack per thread gives the call edges. A call is a call instruction after which the stack pointer dropped by 8;
the frame records the stack pointer at the callee's entry. A frame ends when the stack pointer rises above it, which is a
return, but also a `longjmp` or a C++ exception unwinding several frames at once (`tests/nfcgrind/eh.cpp`: the throw from
`leaf` drops the frames of `leaf`, `mid` and `top`). The edge's inclusive cost is the thread's count at the end minus its
count at the call.

A call through the PLT is a call of the function its jump lands in: the frame waits until the thread runs code outside
any PLT entry at the frame's stack pointer (after lazy binding's resolver too), and the edge goes to that function. The
PLT entry's own instructions are self cost of `NAME@plt` and inside the edge's inclusive cost.

The report's inclusive Ir of a function counts its outermost active calls only, so recursion is not counted twice. The
callgrind file keeps the plain edges (as callgrind does with `--separate-recs=1`); KCachegrind finds the cycles.

### Agreement with callgrind

`tests/nfcgrind/run.sh` compares the self Ir of the program's functions, and of each line of its source, with
`valgrind --tool=callgrind --skip-plt=no`, for a gcc `-g` build of `tests/nfcgrind/prog.c` (recursion, a loop, a
signal handler, two threads), for `tests/nfcgrind/eh.cpp` (exceptions), and for an `./nfcxx -g` Path B build of
`prog.c`. All of them agree exactly. Two differences are expected and are left out of the comparison:

- callgrind's default `--skip-plt=yes` adds a PLT entry's instructions to its caller when the entries are in `.plt`
  (Path B's links), but not when they are in `.plt.sec` (gcc's `-fcf-protection` links); nfcgrind keeps them as
  `NAME@plt` in both cases.
- Code that chooses by CPU features (glibc's `memcpy`, `strlen` and friends through IFUNCs) takes another branch under
  valgrind's emulated CPU, so libc's counts and the totals differ.

## Speed

A ptrace stop per instruction: about 17,000 instructions a second in this container (a VM, where each debug trap exits
to the hypervisor; 50 µs a step, nearly all of it in the kernel). Bare metal is faster, but it stays far slower than
callgrind, so it is for small inputs. Most of a small program's count is the dynamic loader's start-up (some 100,000
instructions with an empty environment, 250,000 with this container's), which `--collect-from=main` skips: the program
runs at full speed to a breakpoint at `main` and is counted from there, threads it starts included.

Ways to make it faster, not done: `PTRACE_SINGLEBLOCK` (a trap per taken branch, with an instruction-length decoder to
count the block), or running code without a line table at full speed between a call and its return (which loses the
callbacks it makes, `qsort`'s comparator say).

For counts at native speed, `./nfcxx --profile-ir` compiles the counters into the program instead
(`docs/notes/profile-ir.md`); nfcgrind is its reference in `tests/profile-ir/run.sh`.

## Limits

- x86-64 Linux only.
- Code that changes at an address already seen (a JIT reusing memory, `dlclose` then `dlopen` at the same place) keeps
  the first description of the address.
- A child made by `fork` is not followed; `exec` in the program is.
- With `--collect-from`, the breakpoint is set in the program's own file only; threads that run before it is hit are not
  counted until they stop after it.
- The callgrind file has no `fn'N` recursion levels and no `jump=` records.

Relation to the rest of the profiler (`docs/notes/profiler.md`): `--profile` times calls at run time and its
`sites.self_instructions` comes from a callgrind file (`tools/prof/prof2sql.c`). nfcgrind writes the same format, so it
could stand in where valgrind is not installed; that has not been tried with `prof2sql` yet.
