# BEAM to Path B IR (tools/beambc): Erlang, Elixir and Gleam

Status: **started.** The reader (M1) is done and tested; the first slice of the lowering (M2) runs: a test module and OTP's
own `lists` (175 functions) are lowered to C, attached to the loaded modules in a patched erts and give the interpreter's
results, errors included, with the compiler and `io:format` running on the lowered `lists` ("M2 results"). It beats the interpreter on `fib` and is level on list building, loses on deep non-tail recursion (direct calls between lowered
functions, a trap to the emulator every 64 levels), takes only a subset of
the instructions (no `receive`, binaries, `apply`, floats), and is not wired into the driver. The
statements about erts below were read from OTP-29.2's source, or checked by the M0 spike (`tools/beambc/spike/`, not built
by the repo's build or CI) and the M2 runs, or are marked unchecked. The repo has no `./nfcxx prog.erl` yet.

The idea is the one `ocamlbc` already uses (`ocaml-pathb.md`): let the language's own compiler produce bytecode,
lower that bytecode to Path B IR one function at a time, let QBE make machine code, and link it with the language's
own runtime. The result is ahead-of-time machine code for BEAM modules. It is not a new compiler for Erlang, Elixir
or Gleam, and it does not specialize an interpreter.

```
./nfcxx prog.erl -o prog            # proposed: erlc, then beambc
./nfcxx --beam-entry app:main a.beam b.beam -o prog   # proposed: from .beam files already built
./nfcxx proj/ -o prog               # proposed: a Gleam project (gleam.toml): gleam build --target erlang
```

## What is reused and what is new

| Piece | Where it comes from |
| --- | --- |
| Parsing, types, pattern-match compilation, optimization, `.beam` files | `erlc`, `elixirc`, `gleam build --target erlang` (which writes `.erl` and calls `erlc`) |
| IR, QBE IL, assembly | Path B (`scripts/pathb-qbe-emit.rb`, `3rd/qbe`); `ocamlbc` needed no emitter change |
| Terms, GC, BIFs, scheduler, ports, ets, binaries, the `.beam` loader | OTP's erts, built from a pinned release (OTP-29.2 in the spike), with two small patches |
| Chunk reader, instruction decoding, lowering to IR, region table, driver | **new** (`tools/beambc`, `scripts/nfcxx-beam.rb`) |
| Runtime glue: attaching lowered functions to loaded modules, resume stubs, yields | **new** (`tools/beambc/runtime/`; the spike's `beambc_probe.c` is the first sketch) |

Compare with BeamAsm, the JIT OTP has had since 24 on x86-64 and AArch64. It already turns BEAM code into machine
code, at load time and per module. What this adds is a whole-program view (closed world), a static executable, and
this repo's tooling (QBE, `nfcgrind`, `-g`). The baseline to report is `erl` with the JIT and with `--disable-jit`
(the interpreter, `beam_emu.c`); matching BeamAsm is not a goal, beating the interpreter is.

## Pipeline

```
a.erl / a.ex / gleam project --erlc, elixirc, gleam--> *.beam (OTP's compiler, the standard library's beams too)
*.beam --beambc: chunks, code, literals, imports, exports--> IR modules (producer "beam-OTP-NN")
                                                      + data.c (atoms, literals, export and import tables, line tables)
IR  --scripts/pathb-qbe-emit.rb--> QBE IL --qbe--> assembly   (in parallel, parts of about 512 KB as ocamlbc does)
asm + data.c + runtime/beamrt.c + erts (static) --cc--> prog
```

The module set is closed: the entry module, everything reachable through `ImpT` imports, and the OTP modules the
runtime itself needs. A computed call (`apply/3`, `erlang:apply`, `Mod:Fun()`) goes through a table of every
module in the program; a module that is not in it is `undef`, as in an embedded-mode node with nothing to load.

## What a `.beam` file gives the lowerer

An IFF file of chunks: `AtU8` (atoms), `Code` (header with the instruction-set version, highest opcode, label and
function counts, then the instructions in compact-term encoding), `StrT`, `ImpT`, `ExpT`, `LocT`, `FunT`, `LitT`
(zlib-compressed external-term literals), `Line`, `Attr`, `CInf`, and in newer releases `Type`. The `Code` chunk
holds the generic instructions (the opcodes of OTP's `genop.tab`, a few hundred counting variants). The loader inside
erts rewrites them into specific ones with the rules in `ops.tab`; beambc reads the generic form and does its own
selection. The oracle for the reader is `beam_disasm:file/1` (the decoder of every `.beam` in OTP's `lib`).

Facts the lowering relies on (checked in M0: the first three, and the reduction counting):

- **State at calls.** Between calls a function's values are in `x` registers (arguments and results, the calling
  convention), `y` registers (a stack frame on the process stack, with the continuation pointer), and the floating
  point registers. At a call, a yield, a GC or a `receive` wait, all live values are in `x` and `y`, in memory that
  erts owns. So suspending a process is writing the resume address and returning; there is no machine stack to save.
  This is easier than the OCaml case.
- **Code addresses.** erts finds a function, a line, a catch handler or a return address from a code pointer. The
  lowered code needs code pointers that erts accepts: an address per function, per label that can be returned to, and
  per catch label (a `try` tag in a `y` register names a code address). Stack traces, `erlang:process_info(current_stacktrace)`,
  `error_logger` output and `try ... catch Class:Reason:Stack` all need the mapping from such an address to a module,
  function, arity and line (the `Line` chunk).
- **GC and heap.** `test_heap`, `allocate*`, `gc_bif*` and similar instructions state how many words and how many `x`
  registers are live; the lowered code calls erts's collector at those points, with `x` in memory.
- **Reductions.** erts counts reductions at calls and yields when the budget is gone (4,000 per slice in current
  releases). Lowered code must decrement the counter at every call and loop back-edge, or a process never gets
  pre-empted.

## Integration with erts

erts without the JIT runs every process in `process_main` (`beam_emu.c`), a loop of threaded code that also runs the
scheduler. The M0 spike found a way in that leaves it untouched ("M0 results" has the evidence): **patch the entry of
a function the stock loader has loaded.** erts keeps loading the `.beam` files itself, with its own code areas,
export tables, literal areas, line tables and stack traces. The lowered code is then attached function by function,
the way `erlang:load_nif` attaches a C function to a stub:

- the function's first two code words become `call_bif` and a C function pointer, `Eterm f(Process *c_p, Eterm *x,
  ErtsCodePtr I)` (the three words before it are the function's own `ErtsCodeInfo` MFA);
- the C function is the lowered code. It returns a value (the emulator returns it to the caller), or `THE_NON_VALUE`
  with `freason == TRAP` and `c_p->i` set (the emulator continues there: a tail call, a call into emulated code, or a
  yield), or `THE_NON_VALUE` with another `freason` (an exception, with the patched function in the stack trace);
- a call from lowered code into emulated code pushes a frame on `c_p->stop` with a return address that is a resume
  stub, `[MFA x3][call_bif][resume function]`, placed in the function's own code area so erts maps it to the function;
- anything not lowered stays interpreted, so lowering can be partial and incremental.

The standalone program is then erts (patched, linked statically), the lowered object code, and the `.beam` files
embedded; at start-up each embedded module is loaded by erts's loader and the lowered code is attached by matching
the module's MD5 (`BeamCodeHeader.md5_ptr`).

This replaces the two modes the first version of this note proposed. The dispatcher that replaces `process_main`
("Mode B") and registering modules without erts's loader are not needed for a first version. Two small erts patches
are: the loader must leave room in every lowered function (see "M0 results", padding), and the glue must be linked
into erts, because `beam.smp` exports only its driver and NIF API (290 dynamic symbols), not the internals the glue
calls. Cost still to measure: every transition between emulated and lowered code goes through `call_bif`.

## Lowering

### Regions and functions

One IR function per BEAM function, entered at its label. Further entry points (return addresses after a call, the
targets of `catch`/`try`, `loop_rec` and `wait` resume points, `select_val` targets that other functions never reach
stay plain labels) go through an entry `switch`, as `ocf_N(st, entry)` does in `ocamlbc`. Branches inside a function
are `goto`s. Parts of about 512 KB are emitted and assembled in parallel, for the reason the OCaml note gives (the
emitter's time grows faster than the module).

### Registers

`x` registers stay in the process's `x` array in memory at first (BIFs and the collector read them). Within a basic
block they can live in SSA values and be stored before any call, GC, yield or instruction that can raise; that is the
first optimization. `y` registers are slots of the stack frame in the process's heap block; `allocate` and
`deallocate` move the stack top as erts does. Floating point registers (`fmove`, `fconv`, `fadd`...) become IR
doubles, with the error check that `fcheckerror` stands for (`badarith` on a non-finite result).

### Instruction groups

| Group | Lowering |
| --- | --- |
| `move`, `get_list`, `get_tuple_element`, `put_list`, `put_tuple2`, `set_tuple_element` | inline loads and stores with erts's term tags (headers read from erts's own `erl_term.h`, not copied) |
| `is_*` type tests, `is_eq_exact`, `is_lt`, `test_arity`, `select_val`, `select_tuple_arity`, `jump` | inline compares and a `switch`; `select_val` on atoms is a jump table over atom indexes |
| `gc_bif1/2/3`, `bif0/1/2` | known small-integer fast path inline (`+`, `-`, comparison, `band`, `bsl` with overflow check); everything else a call to erts's BIF entry, with the failure label |
| `call`, `call_only`, `call_last`, `call_ext*`, `apply*`, `call_fun*`, `make_fun3` | direct IR call or tail jump to a known lowered function; through the export table for `call_ext` and `apply`; fun entries through the closure's entry; reduction check on every one |
| `allocate*`, `test_heap`, `init_yregs`, `deallocate`, `trim`, `return` | stack and heap bookkeeping inline; GC by call to erts at the stated live count |
| `try`, `try_case`, `catch`, `raise`, `badmatch`, `case_end`, `if_end`, `build_stacktrace` | catch tags as erts expects; an exception from a BIF is delivered to the handler's address through the entry switch |
| `put_map_*`, `get_map_elements`, `has_map_fields`, `is_map` | calls to erts's map routines |
| `bs_*`, `bs_match`, `bs_create_bin`, `bs_start_match*` | calls to erts's binary routines (`erl_bits.c`); no inline matching in the first version |
| `send`, `loop_rec`, `remove_message`, `wait`, `wait_timeout`, `recv_marker_*` | through erts: a trap to the emulator, which schedules, or a resume stub that is called again when the message arrives or the timer fires |
| `line`, `executable_line`, `debug_line` | feed the line table in `data.c`; no code |
| `trace`, `breakpoint`, `i_*` specific instructions | not in the file; tracing and breakpoints on lowered code are refused (see "Limits") |

### Known callees

A closed world makes most calls static: `call` and `call_ext` to a module in the program with a literal function
name become direct IR calls, and `call_ext_only` to a known function a tail jump. Cross-module inlining, using the
`Type` chunk's argument types to drop tests, and unboxed small-integer loops are later steps, not the first version
(as `ocaml-pathb.md` separates its first lowering from "Performance").

## Gleam and Elixir

**Gleam.** `gleam build --target erlang` writes `.erl` files under `build/dev/erlang/<pkg>/_gleam_artefacts/` and
runs `erlc`, leaving `.beam` files in `build/dev/erlang/<pkg>/ebin/`, one directory per dependency. A Gleam project
needs `gleam.toml`; the Gleam compiler has no single-file mode, so the driver input is a project directory (a
`.gleam` file by itself is refused). The entry is `<pkg>:main/0`. `gleam_stdlib` is mostly Gleam plus
`gleam_stdlib.erl`, whose foreign calls use `unicode`, `binary`, `maps`, `lists`, `re` and `io`. Printing goes through
`io:put_chars`, which sends to the group-leader process, so printing needs processes and the `io` server running.
`gleam_otp` and `gleam_erlang` use processes and selectors, so the full process model is needed for them.

**Elixir.** `elixirc` writes `.beam` files; the `elixir` application (Kernel, Enum, String, Protocol consolidation) is
a large module set, and `IO.puts` goes through the `io` server. Booting needs the `elixir` application started and
`:code` behaving as in a release. Taken after Gleam.

**An alternative for Gleam alone.** `gleam build --target javascript` writes plain JavaScript; the repo already
embeds QuickJS-NG (`poly.md`). That would run pure Gleam with no new runtime work, but it is not BEAM: no processes,
no `gleam_otp`, no OTP libraries. It is worth keeping as a cheap check on the Gleam examples and as a fallback; it is
not what this note proposes.

## Start-up

A normal erts boot loads `init`, reads a boot script, and starts `kernel` and `stdlib` from disk through
`erl_prim_loader`. The standalone program cannot do that. Two options, chosen in M0 and M5:

1. Embed the OTP modules a program needs and run a cut-down boot (`otp_ring0` and `init` from the preloaded set, the
   application controller, the code server in embedded mode, the `io` server, then `Mod:main()` in a process).
2. A minimal boot: start the entry function in a bare process with a stub group leader. Fast, wrong for anything that
   reads application environment or uses `code`.

Until `io` works, the first milestones print with `erlang:display/1` and exit with `erlang:halt/1`, both BIFs.

## Tests (planned)

`tests/beambc/run.sh [NAME ...]`, with programs in `tests/beambc/progs/`, run natively and under `erl -noshell`, the
output, the exit status and stderr compared (as `tests/ocamlbc/run.sh` does against `ocamlrun`); exit 77 and a
SKIP line without `erl` and `erlc` of the pinned release. In order:

1. The reader: every `.beam` of the pinned OTP's `kernel` and `stdlib` decoded and compared with `beam_disasm:file/1`.
2. Sequential: arithmetic, atoms, tuples, lists, `lists:*`, recursion and tail recursion to a depth of millions,
   records, pattern matching, `case`/`if`, guards.
3. Exceptions: `try`/`catch`, `error`, `throw`, `exit`, `badarith`, `badmatch`, stack traces with lines (`-g` analog).
4. Data: maps, binaries (comprehensions, `<<X:8, Rest/binary>>`), strings, big integers, floats.
5. Funs and closures, `apply`, higher-order `lists` and `maps` functions.
6. Processes: `spawn`, `send`, `receive` with timeouts, links, monitors, a scheduler under load, pre-emption of a
   loop that never calls a BIF.
7. Gleam: the language tour's examples as a project, `gleam_stdlib` tests, then `gleam_otp`.
8. Elixir: `Enum`, `Map`, `String`, structs, protocols, `GenServer`.

CI would add a `beambc` job beside `ocamlbc` that installs the pinned OTP.

## Milestones

- **M0, spike. Run; results below.** Still open from it: the boot of a standalone program and the interactions listed
  under "Not checked".
- **M1, reader. Done** (`tools/beambc/beam_file.rb`, `tests/beambc/run.sh`). `tools/beambc` chunk reader, compact-term decoder, generic opcode table generated from the pinned
  OTP's `genop.tab`, `--dump`; test 1 above.
- **M2, sequential subset. First slice done** ("M2 results"; literals, `bif`/generic `gc_bif`, floats, bignum literals and the loader padding are next).  `call`/`return`, moves, tests, `select_val`, small-integer arithmetic, tuples, lists,
  `allocate`/`test_heap` with GC, literals; tests 2 and the first of 3, printing with `erlang:display/1`.
- **M3, the rest of the sequential language.** Exceptions and stack traces, funs, maps, binaries, floats, big
  integers; tests 3 to 5.
- **M4, processes.** Reduction counting, `receive`, `send`, `spawn`, timers; test 6.
- **M5, the driver and Gleam.** `scripts/nfcxx-beam.rb` (`.erl`, `.beam`, project directories), the module set from
  `ImpT`, `io` working; test 7.
- **M6, Elixir.** Test 8.

## M0 results

Setup, as run by hand (`tools/beambc/spike/`): OTP-29.2 cloned shallow from `erlang/otp`, `./otp_build autoconf`,
`./configure --disable-jit --without-ssl --without-termcap --without-javac --without-odbc --without-wx`, `make -j4`;
the full build stops in the `debugger` application (warnings as errors on `wx_object`), so `make -k` and `make -k
install` give `erl` and `erlc`; `erlang:system_info(emu_flavor)` is `emu`. Then `otp-29.2-probe.patch` (one object in
the emulator's Makefile, two `erts_debug` BIFs) and `beambc_probe.c` added to `erts/emulator/beam/`, `make emulator`,
and the new `beam.smp` copied into the install. `probe.erl` and `probe2.erl` are the tests, run with `erl -noshell`.
This is a record of what was done, not a script that has been run end to end.

| Question | Result |
| --- | --- |
| Can lowered code be entered from the emulator and leave through it? | Yes. Patching a loaded function's first two words to `call_bif` and a function pointer works for local and remote callers. Native `fib(22)` returns 17711, as the emulated one. |
| Tail call out of lowered code | Yes: `freason = TRAP`, `c_p->i = <emulated function>`. `tail(5)` returns 1005. |
| Exceptions from lowered code | Yes: `freason = BADARG` gives an `error:badarg` whose stack trace starts with the patched function, then its callers. |
| Call into emulated code and resume in lowered code | Yes. A 2-word frame `[CP/NIL][y0]` on `c_p->stop`, the return address a resume stub inside the function's old body. `call(7)` returns 1014. |
| GC while a lowered frame is on the stack | Yes. 50 forced collections in the callee, the saved list (300 elements) intact in `y0` when the lowered code resumed. |
| Stack traces through a resume stub | Yes. An error in the callee shows `[{probe,crash,1},{probe,callerr,1},...]`: erts finds the function from the stub's address, because it lies in the module's registered range. |
| Pre-emption of a lowered loop | Yes. The loop charges one reduction per iteration and, when `c_p->fcalls <= 0`, stores its state in `x0` and traps to its own resume stub. A 3,000,000-iteration loop gave a second process 751 turns on one scheduler (3,000,000 / 4,000 is 750). |
| Reduction counts | The emulator charges one reduction per call and one per return: emulated `fib(22)` was 114,602 reductions, the probe's native one 57,319 at one per call. Lowered code that must match `process_info(reductions)` and scheduling charges two. |
| Room in loaded code | Not enough in general. The loader pads only functions that may become NIFs (`needs_nif_padding` in `emu/predicates.tab`: a BIF, or any function in a module that references `erlang:load_nif/2` and has no `-nifs()` that excludes it). In 1,020 functions of ten stdlib modules, 1 has fewer than 2 words (too small for the entry), 56 fewer than 5, 219 fewer than 9 (the probe's one entry plus one stub). So the loader needs a patch that pads every lowered function with 2 words plus 5 per return address. The probe used functions that were big enough, and a never-called `erlang:load_nif/2` in its modules. |
| Can the glue be a separate shared object? | No. `beam.smp` exports 290 dynamic symbols, none of the internals (`erts_garbage_collect`, `erts_lookup_function_info`...). The glue links into erts. |

### erts built with nfcc

`nfcc` (Path B and QBE) was set up in the same session (`git submodule update --init --depth 1 3rd/qbe 3rd/edg`,
`scripts/setup-qbe.sh`, `scripts/setup-pathb.sh`, `scripts/setup-edg.sh`; the last gives the `libC.a` that nfcc links
with) and pointed at the OTP-29.2 emulator: `make ... CC=nfcc EMU_CC=nfcc`. The emulator's Makefile hard-codes
`EMU_CC = gcc` for `beam_emu.c`, the interpreter loop, so that one needs the override too.

- All 150 objects of the `emu` flavor compile through nfcc, `beam_emu.c` (computed goto) included, about 1.5 minutes on 4
  cores, and link into a `beam.smp`. Only `.comment` sections tell the gcc and Path B objects apart: none of the Path B
  objects has one.
- The first such `beam.smp` booted and compiled modules, then **crashed with a segfault** in the scheduler thread after
  about ten modules. Swapping objects between the gcc and the nfcc build (a bisect script, 150 objects, ten runs) found
  one object, `beam_emu.o`, and then, after fixing it, `erl_process.o`. Both had the same cause. `process_main` and the
  scheduler never return, and the emitter allocated the operand block of each inline `asm` statement (erts's atomics,
  `lock; xchg`...) at the statement. QBE treats only an `alloc` in the start block as a frame slot; one anywhere else
  is dynamic stack until the function returns. Every execution of an `asm` statement in the loop took 48 more bytes,
  and the 1 MB scheduler stack was gone after a few thousand instructions (`+sss 2048` made the crash go away, which
  gave the hint; the crash site was `rsp` at the bottom of the stack mapping).
- **Fixed in the emitter** (`scripts/pathb-ssa-qbe.rb`, `asm_block_lines`): one operand block per function, `%asmb`,
  allocated with the other frame slots in `allocs`, sized for the statement with the most operands (the statements do
  not nest). `tests/c/inline_asm_loop_stack.c` runs two `asm` statements 6,000,000 times in a loop: a segfault before,
  exit 42 after. The 12 other `tests/c/inline_asm_*.c` still pass (run by hand against nfcc, not through
  `tests/c/run.sh`).
- With every object rebuilt after the fix, the all-nfcc `beam.smp` compiles 60 stdlib modules (`erlc`) to beams
  byte-identical to the gcc-built erts's, and `probe.erl` and `probe2.erl` give the same results as on the gcc build.
- Speed of that interpreter, one machine, 4 shared cores, two runs each, `+S 1:1`, against the gcc build's `fib(32)` 45 ms,
  sorting a million hashes 0.57 s and 300,000 `maps:put` 0.22 s. First build: 332 and 335 ms, 1.12 and 1.15 s, 0.25 and 0.31
  s. Callgrind showed `process_main` at 8.6 times gcc's instruction count (970 million against 113 million for `fib(28)`),
  and two causes were fixed:
  1. The `goto *` of the emulator's dispatch was a switch on a 64-bit label id, lowered to a tree of compares: now a jump
     table (`scripts/pathb-ssa-qbe.rb`, `pathb-switch.md`). It alone did not change the time.
  2. QBE's GVN merged equal instructions of sibling handlers and GCM put the merged value at their common dominator, the
     dispatch block, so every dispatch computed and spilled the values of all the handlers (about 100 extra instructions
     per BEAM instruction). A function with a jump table of 32 or more targets now merges only into a dominating
     instruction (`gvn.c` in the QBE fork, branch `claude/gvn-dominating-with-jump-tables`). `fib(32)` 216 ms (4.8 times
     gcc's), sorting 0.93 s (1.6 times), maps 0.26 s (1.2 times); `process_main` at 563 million instructions, 5 times.
  What is left is the shape of the dispatch: one shared block with a phi for every value that lives across it, so about
  nine values are stored to stack slots at every dispatch and the table index is range-checked twice (once by the
  emitter's 64-bit test, once by `jtab`). Threaded dispatch, a table jump at the end of each handler, would remove them
  but is 500 jump tables of 500 targets for QBE. So the plan stands as the design says: erts stays on the host compiler,
  and only the glue and the lowered code go through Path B. The comparison that matters for lowering, lowered code against
  the gcc-built interpreter, is not measured.

Not checked, and the next things to look at (erts built with nfcc is the section above):

- Tracing and breakpoints: `erlang:trace_pattern` writes into the first code word, which the patch has taken. Lowered
  functions are expected to be refused for tracing.
- Code upgrade and purge of a patched module; `-on_load`; modules loaded after start-up.
- Access to literals and atoms from lowered code: planned through per-module tables filled when the code is attached
  (`code_hdr->literal_area`, atoms by `erts_atom_put`), not tried.
- Binary matching, maps, funs, floats and big integers: none of the probe touched them.
- The JIT build, whose NIF trampoline and code layout differ. This design is for the interpreter build.
- The boot of a standalone program (Start-up).

## M2 results

The reader (`tools/beambc/beam_file.rb`, 664 beams of the OTP-29.2 build tree round-trip; `tests/beambc/run.sh` checks 261 of
kernel, stdlib and compiler against `beam_disasm` for instruction and label counts) feeds `tools/beambc/lower_c.rb`, which
writes C. That is a change from the plan above, which said Path B IR: the generated code is mostly erts's term macros
(`is_small`, `make_small`, `tuple_val`, `CMP_LT`, `erts_mixed_plus`...), so C against erts's headers is the cheaper first
producer, and nfcc turns it into Path B IR and QBE like the rest of erts. Emitting IR directly stays the plan once the
instruction set is covered and the macros have a table.

- **Shape.** One C function per BEAM function with an entry switch (`entry` 0 is the start, `K` the Kth resume point), x
  registers in `reg`, y registers on the process stack (`E[1 + n]`, `E[0]` the continuation-pointer word), so the state at
  every call is the one the emulator keeps. `tools/beambc/runtime/beambc_rt.h` has the frame, heap and error helpers,
  `beambc_rt.c` the attach BIF `erts_debug:beambc_attach/1`, `otp-29.2.patch` the two lines for erts's Makefile and BIF table.
- **Calls.** Every call (local, external, tail or not) is a trap to the emulator: `c_p->i`, `c_p->arity`, `freason == TRAP`.
  A non-tail call first stores the address of its resume stub in `E[0]`; the stub (`[MFA x3][call_bif][function]`, in the
  function's own old code) calls the function again at the resume point. Reduction counting, yielding and the deep
  recursion of non-tail calls (100,000 frames in the tests) are the emulator's, as in M0.
- **Errors.** An exception leaves with `THE_NON_VALUE`, `freason` and a code pointer in `E[0]`: in a frame that slot is `NIL`,
  and `erts_printable_return_address` reads it as a pointer (the first version crashed there), so a function with a frame
  reserves one more stub as the stand-in. A failed `+`, `-` or `*` reports `erlang:'+'/2` with its arguments, `badmatch`,
  `case_end`, `if_end` and function clause the function itself. The stack traces printed in the tests have the same
  frames as the interpreter's, `{lw,sum,1,[{file,"lw.erl"},{line,10}]}` included.
- **Instructions taken.** `label`, `line`, `move`, `swap`, `jump`, `return`; all calls; `allocate*`, `test_heap`,
  `deallocate`, `trim`, `init`, `init_yregs`; the type tests (`is_integer`, `is_atom`, `is_nil`, `is_list`, `is_nonempty_list`,
  `is_tuple`, `is_map`, `is_float`, `is_number`, `is_pid`, `is_boolean`, `test_arity`, `is_tagged_tuple`), `is_eq_exact`,
  `is_ne_exact`, `is_eq`, `is_ne`, `is_lt`, `is_ge`; `select_val`, `select_tuple_arity`; `get_list`, `get_hd`, `get_tl`,
  `put_list`, `put_tuple2`, `get_tuple_element`, `set_tuple_element`; `gc_bif2` for `+ - *` (small integers inline,
  `erts_mixed_*` otherwise); every other `bif0`, `bif1`, `bif2`, `gc_bif1`, `gc_bif2`, `gc_bif3` through the BIF's C function
  (`bif_table[].impl`, the one the emulator's guard-BIF instructions call; `erlang:length/1`, which traps, is refused);
  literals; funs (`make_fun3`, `call_fun`, `call_fun2`, `is_function`, `is_function2`); `try`, `try_end`, `try_case`,
  `try_case_end`, `catch`, `catch_end`, `raise`, `raw_raise`, `build_stacktrace`; `is_binary`, `is_bitstr`, `is_reference`,
  `is_port`; `badmatch`, `case_end`, `if_end`, `badrecord`. A function with any other instruction, or an integer that is not a
  small, is left to the interpreter whole, and the lowering prints which and why. `--census` counts the reasons over a set of
  beams: of the 15,650 functions of OTP-29's stdlib and kernel, 14,264 (91%) lower. What is left, by the number of functions it
  stops: the receive family (`send` 206, `loop_rec` 166, `recv_marker_*`, `wait`...), the `bs_*` binary instructions (about
  580), `apply` and `apply_last` (276), floats (`fconv`, `fmove`), `bs_init_writable`, and the native-record instructions.
- **Maps and records.** `put_map_assoc` and `put_map_exact` call erts's `erts_gc_update_map_*` with the keys and values as the
  loader-tagged register references those functions expect (they read the registers again after a collection, so values copied
  into an array would go stale), the pairs sorted at run time into the loader's key order (`erts_cmp_flatmap_keys`; only a single
  pair may have a register key), `get_map_elements` and `has_map_fields` through `get_map_element`, `update_record` as a copy of
  the tuple with the updates (the `reuse` hint is ignored: the copy is always correct). Flat and hash maps, empty maps and
  100-key maps are in the test.
- **`erlang:length/1`** of a long list yields: the loop is a resume point of its own, `erts_trapping_length_1` returns with its
  state in `x(Live)..x(Live + 2)`, the function traps to its own stub, and the loop goes on after the context switch (a
  300,000-element list in the test). Integers that are not smalls are literals the lowering adds to the module's table.
- **Exceptions.** A `try` or `catch` makes a catch tag, a row of erts's catch table naming a stub, and the stub's resume point
  jumps to the handler label; the emulator's `handle_error` finds the tag on the stack, unwinds to its frame and enters the
  stub like any return address. Making the rows needs the code-index staging the loader uses, so `beambc_attach` takes the
  code-load permission (and yields, as `delete_module` does, if it cannot) when the module has handlers. 82 calls of the test
  module, `try`/`catch`/`after` with every exception class, `catch` expressions and stack traces, equal the interpreter's.
- **Literals.** The loader's literal area is not indexed by literal number once the code is loaded, so the generated C carries
  each literal in external term format and `bc_attach` decodes them again into a literal area of its own with the loader's
  own calls (`erts_decode_ext`, `erts_move_multi_frags` with the literal flag), so the garbage collector leaves them alone.
  Tuples, strings, floats, bignums, binaries and maps as literals, and `select_val` on them (exact comparison), are in the
  test, with collections forced while they are live.
- **A function the loader made a BIF** (`lists:reverse/2`, `keyfind/3`...: their Erlang body is `erlang:nif_error(undef)`) is
  not attached: the attach leaves any function whose first word is already `call_bif` or `call_nif` alone (the first version
  replaced the BIF with the stub body and `lists:reverse/1` raised `undef`).
- **The real `lists`.** The OTP-29 `lists` module, lowered and attached in a running VM: 175 of its functions run lowered (5
  BIF stubs are left; the functions that take funs stay interpreted), 52 calls (sequences, searching, sorting, merging,
  zipping, flattening, key functions, errors) give the interpreter's results, and the compiler (`compile:forms/2`), `io:format`
  and the rest of the system then run on the lowered code (`tests/beambc/lower/lists_check.erl`).
- **Test.** `tests/beambc/lower/run.sh` lowers `lw.erl` (21 functions: recursion, non-tail and tail calls, lists, tuples,
  guards, `select_val`, small and overflowing arithmetic, BIFs, literals) and the real `lists`, builds erts with the result,
  attaches them and compares 57 and 52 calls with the interpreter's: values, error classes and reasons, 100,000-deep
  recursion. 21 and 175 attached, 0 mismatches.
  It needs a prepared tree (`scripts/beambc-erts.sh`, which has not been run from an empty `build/` yet; the test ran against
  the scratch tree of M0).
- **Speed.** One machine, `+S 1:1`, the nfcc-built erts for both columns, three runs each. First version, every call a trap
  to the emulator: `fib(32)` 69 ms interpreted, 82 to 85 ms lowered; summing a 2,000,000-element list 190 against 225 to
  240 ms; reversing it 12 to 14 against 18 to 21 ms (the entry through `call_bif` and the return through a stub cost more than
  the interpreter's own call). With direct C calls between the lowered functions of a module (`depth < BC_MAX_DEPTH` = 64, a
  reduction left, the callee attached; otherwise the trap, which returns the C stack to the emulator's loop, so a
  100,000-deep recursion still runs on the process stack; the return address is stored first so a trap, a GC or an
  exception in the callee sees the stack the emulator would, and a self tail call is a `goto`): `fib(32)` 38 to 39 ms against
  67 to 71 (1.8 times faster), the 2,000,000-element `rev` 11 against 11 to 13, the non-tail `sum` 224 to 230 against 182 to
  196 (slower: one level in 64 still traps). The gcc-built interpreter did `fib(32)` in 45 ms in the same session
  (`bench.erl` of M0, another run), so the lowered code built by nfcc is a little faster than the gcc-built interpreter on
  this function, not a comparison to lean on. Next: x registers in C locals between calls, small-integer loops without the
  tag round trip, the `Type` chunk's argument types to drop tests, cross-module direct calls.
- **The compiler compiles OTP.** `BEAMBC_BIG=1 tests/beambc/lower/run.sh` lowers the whole `compiler` and `stdlib` applications (157
  modules, 50 MB of C in 8 files that nfcc compiles in parallel, about 25 minutes to build), attaches all of them (14,826
  functions; 159 are left to the interpreter or are BIFs), and compiles the 261 sources of OTP's stdlib, kernel and compiler
  (`compile_check.erl`) twice interpreted and twice lowered in one VM. The `.beam` files are equal byte for byte (0 of 261 differ,
  one source does not compile in either run for want of an include path). Two bugs only a program this size found, both fixed,
  both with a test in `lw.erl`: map instructions with a key or value in a `y` register (erts's `y(N)` is `E[N]`, the loader's
  register index counts the continuation-pointer word: the lowering passed `N`, and `maps:merge_with` stored a value under the
  key `[]`), and a function that registered catch handlers and was then left to the interpreter (a `receive`) left rows in the
  module's catch table, so the later handlers got the wrong tags and a stack word of 0 aborted `handle_error`.
  Times, one machine, 261 sources, one VM, two runs each:

  | erts | interpreted | lowered |
  | --- | --- | --- |
  | everything built by nfcc | 195 s, 208 s | 111 s, 109 s (1.8 times faster) |
  | emulator built by gcc, lowered code by nfcc | 73 s, 79 s | 77 s, 77 s (no gain) |
  | gcc interpreter alone (no lowering in that binary) | 77 s | |

  So against the interpreter erts really ships, the lowered code made by nfcc is at parity on this workload, not faster.

- **Profile, and gcc for the generated C.** Callgrind on the compile workload (`ccprof.erl`, 12 sources, steady state) and the
  call counts in its output (`calls=` lines, split by who calls whom) showed two things. (1) The lowered code compiled by nfcc
  and QBE needed 3.86 G instructions for work the interpreter did in 2.7 G of `process_main`: the generated C is dense in memory
  traffic (x registers in `reg[]`, `E[n]` frames) and QBE does not turn that into good code; gcc does. Compiling the same C with
  gcc (`CC=gcc` for the glue and the eight chunks, 5 minutes) took the full run from 77 s to 62 s. (2) Control moved between the
  emulator and lowered code 76 million times (31 million entries through `call_bif`, 45 million returns through resume stubs)
  against 15 million direct calls. Every call outside the module, to a BIF or to a fun was a trap. Now a call through an export or
  a fun whose target's first code word is `call_bif` (a BIF, or a function with lowered code attached: both take their
  arguments in the x registers and return a value, so they have the same C signature) is a C call, with what `call_bif` does
  around it (`c_p->current`, `c_p->arity = 0`, the reduction, the garbage collection after a BIF that left heap fragments,
  `bc_native_call`); the C depth is bounded in a thread-local, as the depth of direct calls inside a module was; at the limit
  or without reductions the call is a trap. The emulator-to-lowered transitions dropped to 4 million.

  | erts | interpreted | lowered |
  | --- | --- | --- |
  | gcc for everything, generated C by nfcc | 73 s, 79 s | 77 s, 77 s |
  | gcc for everything, generated C by gcc | 74 s, 74 s | 62 s, 62 s (1.19 times) |
  | the same, with native calls across modules | 72 s, 71 s | 56 s, 56 s (1.27 times) |

  The results are equal in all three (0 of 261 differ). What stays interpreted (813 functions of the 157 modules) was measured by
  tracing them with `call_count` during the compile (`ccdyn.erl`): 1.2 million calls in 30 sources, most of them
  `beam_ssa_type:type/5` and `simplify/2` (`is_function2` with a register arity, now lowered), `string:trim_t/3`,
  `beam_ssa_codegen` and `unicode_util` (binary matching: 527 of the 813 functions use `bs_start_match3/4` or `bs_create_bin`),
  `apply` and the `epp` process protocol (`receive`, `send`). The rest of the time is erts's C functions that a program of this
  kind lives in (maps, `eq`, term comparison, the collector, about 60%), which lowering does not change. The next steps by size:
  the `bs_*` instructions, then `apply`, then keeping x registers in C locals between calls.

- **Padding.** Stubs live in the function's own code, and the loader pads only NIF candidates, so `otp-29.2.patch` also makes the
  loader (`emu_load.c`, `predicates.tab`) ask the glue (`bc_min_words`) how many words a function with lowered code needs (2 for
  the entry and 5 per stub) and pad to that. With it no function of the test module is skipped (3 were). The attach is still
  explicit, not on module load.
- **Funs.** `make_fun3` takes the loader's own fun entries (`erts_fun_entry_put` with the FunT row and the module's MD5, found
  again at attach), `call_fun` and `call_fun2` call erts's `call_fun` helper (it resolves the fun, copies its environment over
  `x(Arity)`, and returns the code address or sets the error), then trap to it with a resume stub; `is_function` and
  `is_function2` with a constant arity. The real `lists` now lowers 239 functions, `map`, `filter` and `foldl` included.

### Binary matching, and the stock JIT as a baseline

The match family is lowered against the new `ErlSubBits` match context: `bs_start_match3/4`, `bs_match` (`ensure_*`, `skip`, `integer`, `binary`, `get_tail`, `=:=`), `bs_get_binary2`, `bs_get_integer2`, `bs_skip_bits2`, `bs_get_utf8`/`bs_skip_utf8`, `bs_get_tail`, `bs_get/set_position`, `bs_test_tail2`, `bs_test_unit`. Heap needs follow `GC_TEST_PRESERVE` (the context is kept in `reg[live]` across a collection). 93.7% of compiler, stdlib and kernel functions now lower (19,737 of 21,067). Still interpreted: `bs_create_bin` (244 functions), `send`, `apply`/`apply_last`, `loop_rec` and the other receive instructions, `bs_init_writable`.

With the family in, the lowered compiler still compiles OTP's 261 sources identically (0 differ): 14,949 functions attached.

Compiling the 261 sources, two runs each, against a stock OTP-29.2 built with the JIT (gcc):

| Build | Run 1 | Run 2 |
| --- | --- | --- |
| gcc interpreter | 72.6 s | 72.1 s |
| gcc interpreter + lowered C (gcc) | 54.8 s | 51.9 s |
| stock JIT | 43.8 s | 43.7 s |

The lowered C is about 1.4x faster than the interpreter and about 1.2x slower than the JIT, with the receive, send, `apply` and `bs_create_bin` functions still interpreted and about 60% of the time in erts C functions both builds share. 20,000 processes: 2.7 s lowered, 3.0 s JIT; idle process 2.7 KB in both.

### Construction, apply, send, and the JIT's per-function profile

`bs_create_bin` is lowered by a static description of its segments (the type a fixed size makes, the unit, the flags literal, the string bytes) and `bc_create_bin` in the runtime, which is the emulator's loop with the operands resolved after any collection (a source in a register moves when the heap does). `bs_init_writable`, `apply`, `apply_last` (through `fixed_apply`; a tail `apply` of `erlang:error/1,2,3`, `exit/1` or `throw/1` does not get the emulator's stack adjustment, so the top frame of that one stack trace differs) and `send` are lowered as well. 98.3% of compiler, stdlib and kernel functions lower (20,717 of 21,067); what is left is the receive family (`loop_rec`, `recv_marker_*`, `wait_timeout`) and the float register instructions. Compiling OTP's 261 sources with the lowered compiler still gives 0 differing outputs (15,494 functions attached).

A sampling profile of both builds (SIGPROF sampler, pcs mapped to MFAs through the generated C, the JIT's perf map and the erts symbols; `-` = lowered ahead) says the lowered function bodies are as fast as the JIT's (4,529 against 4,681 samples) and the lowered build spends 8% more CPU, in three places: map reads (+529 samples: a literal key was hashed on every lookup), `bc_native_call` and the glue around it (+433), and the functions still interpreted (+225, about 3x the JIT's cost for the same work). Done from this: literal map keys are hashed once (`get_map_element_hash`), `map_get/2` and `is_map_key/2` on a map are the lookup itself, `select_tuple_arity` and `select_val` on many small integers are a C `switch`, and `select_val` on eight or more atoms binary-searches a table sorted by the atoms' terms, built the first time the instruction runs. The measured compile time moved little (52.9 to 57.5 s against 69.5 to 76 s for the interpreter, the box being busy), so the remaining gap is the native-call path and the receive family; both erts and the lowered code are built without `-mpopcnt`, and libgcc's popcount is 1% of both profiles.

## Limits (expected)

- **Closed world.** No hot code loading, no `code:load_file` of modules outside the program, no `-on_load` that loads
  a NIF library that is not linked in.
- **One OTP release.** The opcode set, term layouts and erts internals are those of one pinned release; anything else
  is refused, as `ocamlbc` refuses a bytecode with another magic number.
- **No tracing or breakpoints on lowered code.** `erlang:trace`, `dbg`, call-count and breakpoint instructions do not
  see lowered functions: the patch takes the first code word that tracing writes to (unchecked).
- **Binaries are not inlined at first.** `bs_*` calls into erts, so binary-heavy code gets little from lowering.
- **Speed.** Not measured. The code keeps BEAM's calling convention (`x` registers in memory), so the first version
  is expected to be near the interpreter, not near BeamAsm; gains would come from known callees, register-resident
  `x` values and the `Type` chunk, in that order.
- **Size.** The standard library's modules are lowered with the program, so a program that uses `io:format` pulls in
  the formatting code, `unicode` and the `io` server. Part-wise emission is for compile time, not for size.
