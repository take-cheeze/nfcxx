# BEAM to Path B IR (tools/beambc): Erlang, Elixir and Gleam

Status: **proposal.** Nothing here is built, run or measured, and no test script covers any claim. This container has
no `erl`, `erlc`, `elixirc` or `gleam`, and no OTP source, so every statement about erts internals below comes from
OTP's documented design and from memory of its sources. Each one is a thing to check in the first spike
("Milestones", M0), not a fact. The repo has no BEAM, Erlang, Elixir or Gleam support today.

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
| Terms, GC, BIFs, scheduler, ports, ets, binaries | OTP's erts, built from a pinned release |
| Chunk reader, instruction decoding, lowering to IR, region table, driver | **new** (`tools/beambc`, `scripts/nfcxx-beam.rb`) |
| Runtime glue: entry from the scheduler, code-address registration | **new** (`tools/beambc/runtime/`) |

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

Facts the lowering relies on (all to verify, M0):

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

## Integration with erts: two modes, chosen by the M0 spike

erts without the JIT runs every process in `process_main` (`beam_emu.c`), a loop of threaded code that also runs the
scheduler. The two ways to put lowered code under it:

**Mode A, hybrid (the preferred plan if the spike allows it).** The stock emulator keeps running. Each lowered
function is entered from it through one native-call instruction that takes the process, the `x` array and the
instruction pointer, runs until control leaves through something only the emulator does (a call to a BIF that traps,
`apply`, a `receive` wait, a yield, an exception that unwinds, a function that is not lowered), writes the state, and
returns the next code pointer. The emulator continues from there. Consequences: an unsupported instruction means
that one function stays interpreted, not that the program is refused; the milestones can lower functions
incrementally; processes, `receive`, timers and exceptions work as erts already does them. The cost is the cost of
the transition on every call that crosses it.

**Mode B, the dispatcher (as `ocamlrt.c` does).** `process_main` is replaced by a dispatcher with a table from code
pointer to region; every function is lowered; the scheduling part of `process_main` is reimplemented in `beamrt.c`.
Faster for code that stays inside lowered code (a call to a known lowered function is a direct IR call), but it
reimplements part of the scheduler loop and ties the work to one OTP release's internals.

Both modes need modules loaded without erts's own `.beam` loader: the lowered modules register at start-up like erts's
preloaded modules (code header, export table, function table, literal area), the way `preload.c` hands erts the
modules it boots from. The open questions are listed under M0.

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
| `send`, `loop_rec`, `remove_message`, `wait`, `wait_timeout`, `recv_marker_*` | through erts (a return to the scheduler in Mode A; a call into `beamrt.c` in Mode B) |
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

- **M0, spike (decides Mode A or B).** Build the pinned erts with `--disable-jit`, with the host compiler and then
  with nfcc (CoreCLR's GC and Lua were built that way before, `realworld.md`; erts has not been tried). Questions:
  can a hand-written native function be entered from `process_main` and leave through the emulator; do code pointers
  that do not lie in an erts-loaded code area survive `erts_lookup_function_info` and stack traces; can a module be
  registered without the erts loader, as the preloaded ones are; what boots the program (Start-up above); do the
  term and process layouts that `beambc` needs come from public headers. Output: a short appendix to this note.
- **M1, reader.** `tools/beambc` chunk reader, compact-term decoder, generic opcode table generated from the pinned
  OTP's `genop.tab`, `--dump`; test 1 above.
- **M2, sequential subset.** `call`/`return`, moves, tests, `select_val`, small-integer arithmetic, tuples, lists,
  `allocate`/`test_heap` with GC, literals; tests 2 and the first of 3, printing with `erlang:display/1`.
- **M3, the rest of the sequential language.** Exceptions and stack traces, funs, maps, binaries, floats, big
  integers; tests 3 to 5.
- **M4, processes.** Reduction counting, `receive`, `send`, `spawn`, timers; test 6.
- **M5, the driver and Gleam.** `scripts/nfcxx-beam.rb` (`.erl`, `.beam`, project directories), the module set from
  `ImpT`, `io` working; test 7.
- **M6, Elixir.** Test 8.

## Limits (expected)

- **Closed world.** No hot code loading, no `code:load_file` of modules outside the program, no `-on_load` that loads
  a NIF library that is not linked in.
- **One OTP release.** The opcode set, term layouts and erts internals are those of one pinned release; anything else
  is refused, as `ocamlbc` refuses a bytecode with another magic number.
- **No tracing or breakpoints on lowered code.** `erlang:trace`, `dbg`, call-count and breakpoint instructions do not
  see lowered functions (Mode B), or only see the interpreted ones (Mode A).
- **Binaries are not inlined at first.** `bs_*` calls into erts, so binary-heavy code gets little from lowering.
- **Speed.** Not measured. The code keeps BEAM's calling convention (`x` registers in memory), so the first version
  is expected to be near the interpreter, not near BeamAsm; gains would come from known callees, register-resident
  `x` values and the `Type` chunk, in that order.
- **Size.** The standard library's modules are lowered with the program, so a program that uses `io:format` pulls in
  the formatting code, `unicode` and the `io` server. Part-wise emission is for compile time, not for size.
