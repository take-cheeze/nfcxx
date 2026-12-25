# OCaml to Path B IR (tools/ocamlbc)

Status: **first implementation.** OCaml programs compile to native executables through the Path B IR and QBE. The
input is the bytecode executable `ocamlc` writes, of OCaml 4.14 or of OxCaml (see "OxCaml"); every instruction of it,
the linked standard library included, is lowered, and the program runs on OCaml's own runtime (`libcamlrun.a`: the GC,
the primitives, the startup). `tests/ocamlbc/run.sh` checks 19 programs (21 with OxCaml) whose standard output,
standard error and exit status equal `ocamlrun`'s, and the driver route.

```
./nfcxx prog.ml -o prog                     # the driver's .ml route (scripts/nfcxx-ocaml.rb), by scripts/ocaml-build.sh
./nfcxx a.ml b.ml main.ml -o prog           # several units, in link order; an a.mli next to a.ml is compiled first
./nfcxx --emit-ir prog.ml                   # print the IR (one module)
scripts/ocaml-build.sh prog.byte -o prog    # from a bytecode executable ocamlc already wrote (ocamlc -g for backtraces)
tests/ocamlbc/run.sh [NAME ...]             # the suite against ocamlrun (skips, exit 77, without ocamlc 4.14 or OxCaml)
OCAMLC=/path/to/oxcaml/bin/ocamlc ./nfcxx prog.ml -o prog   # OxCaml
```

`apt install ocaml-nox` gives OCaml 4.14.1 on Ubuntu 24.04 and Debian 12. The other flavor taken is OxCaml (Jane
Street's branch, `ocamlc -version` 5.4.0+ox), chosen by `OCAMLC` or `PATH`. Any other version is refused (status 3):
the opcode numbers, the trailer magic (`Caml1999X031`, `Caml1999X595`) and the runtime's layouts are those two's.
Upstream OCaml 5 is not taken (its magic and its runtime's layouts differ from OxCaml's in small ways nobody has
checked).

## The driver

`./nfcxx` takes `.ml` inputs before any other route except `.php` (`scripts/nfcxx.rb` calls
`scripts/nfcxx-ocaml.rb`). Its options are `-o FILE` (default `a.out`), `--emit-ir`, `--keep-intermediates` (or
`NFCXX_KEEP_INTERMEDIATES=1`; the directory is named on stderr), `-g` (passed to ocamlc: the debug events, see
"Backtraces"; `scripts/ocaml-build.sh --ocamlc-flag F` passes any option), and `-O0`..`-O3`, `-Os`, `-w`, which are
taken and ignored. The program is linked with the
OCaml runtime as a whole, so `.ml` inputs are built alone: another input, `-c` or any other option is refused with
status 2. An ocamlc error (syntax, type) is its own message with status 1; a refusal of the front end is status 3.

## Pipeline

```
prog.ml --ocamlc 4.14--> prog.byte (a bytecode executable: CODE, DATA, PRIM, DBUG sections)
        --tools/ocamlbc/ocaml_lower--> IR modules (part-N.ir, producer "ocaml-4.14-bytecode")
                                     + data.c (the code array, the marshaled globals, the primitive and region tables)
                                     + trailer (the DBUG section)
        --scripts/pathb-qbe-emit.rb--> QBE IL --build/pathb-cg/pathb-cg--> assembly          (in parallel, one per module)
        --cc, with tools/ocamlbc/runtime/ocamlrt.c and libcamlrun.a--> prog, then the trailer appended
```

The front end is a producer in the sense of docs/notes/pathb-stage2.md section 1: it emits only forms the IR already
has, and OCaml's machine model is reached through `(call ...)` to the runtime and plain loads and stores. The emitter
needs no change.

### Why the bytecode

The other language producers (Lua 5.4, MicroPython, mruby, Squirrel, CPython) decode the reference compiler's
bytecode, and so does this one. ocamlc has done the type checking, pattern match compilation, closure conversion and
the layout of every value already; its bytecode is a small stack machine (149 opcodes, `caml/instruct.h`) whose
semantics are one C file (`runtime/interp.c`). Lowering it keeps the whole language, objects, functors, GADTs and the
standard library included, without a second implementation of any of it. The cost is that the code keeps the interpreter's calling convention (see "Performance").

## Lowering

### Regions

The code is cut into regions: one starts at 0 and at every function entry (the target of a `CLOSURE` or `CLOSUREREC`,
or the `RESTART` before it). Each region is one IR function

```
long ocf_N(long *st, long entry)
```

that starts at the word offset `entry` (a `switch` over the region's entry points: function entries, return addresses
of `PUSH_RETADDR` and `APPLY1..3`, trap handlers of `PUSHTRAP`, the resume points of `POPTRAP` and `CHECK_SIGNALS`, and
the target of any branch that crosses regions) and runs until control leaves through something known only at run
time: an application, a return, a raise, `STOP`. It stores the machine state into `st` (sp, accu, env, extra_args, and
the pc of a raise) and returns the next code pointer, or a small status number (raise, re-raise, raise without trace,
stop). Branches inside a region are `goto`s to labels.

`ocaml_lower --parts DIR` writes the regions as modules of about 512 KB: they do not call each other, so they are
emitted and assembled separately and in parallel. One module of the whole program (10 MB of IR for a program that uses
`Printf`) takes the emitter minutes, which grows faster than the size of the module; 24 modules take about 8 s in all
on 4 cores.

### The dispatcher

`tools/ocamlbc/runtime/ocamlrt.c` defines `caml_interprete`, so libcamlrun's interpreter (`interp.o` defines nothing
else) is not linked, and every caller of it comes here: the program's start (`caml_startup_code`) and every callback
from C (`caml_callback*`, used by `at_exit`, finalisers, `Printexc` handlers). It maps a code pointer to its region
(an index per code word built at start-up) and calls it, in a loop. Around each region entry it does what interp.c does
at `check_stacks` and `process_actions`: grows the OCaml stack when sp is below the threshold (`caml_realloc_stack`), and
runs pending signals and finalisers with the event frame interp.c builds. A raise goes to the trap frame at
`Caml_state->trapsp`, or returns an exception result when the trap is outside this activation, as interp.c does. A code
pointer outside the program is callback.c's `callback_code` (`ACC`, `APPLY`, `POP`, `STOP`); the dispatcher interprets
those four.

`caml_thread_code` (start-up rewrites each opcode as an address of the threaded interpreter) is made the identity:
`caml_interprete(NULL)` registers a jump table whose entries are `base + opcode`. The code array is never executed; it
stays the target of every code pointer, the code fragment the runtime knows, and the key of the debug events.

A call or return whose target lands in the same region (a recursive call, the return into the caller of it) does not
leave: when the stack has room and no action is pending, it jumps to the region's entry switch. `fib` then runs
without the dispatcher, except at the outermost call.

### Known callees

Some calls name their callee statically, and then the call is a jump to the callee's label, past the entry switch:

- **Recursive groups.** In a function of a `CLOSUREREC` group, `OFFSETCLOSURE n` is the closure of the group's function
  n/3 places on (`fib`'s self-call, mutual recursion).
- **Environments.** A walk over the code (each straight run, reset at every label) follows the closures that `CLOSURE`
  and `CLOSUREREC` make as they are pushed and reloaded on the stack, and records what each one captures. When every
  site that makes closures of code L stores a closure of code M in the same variable, `ENVACC` of that field in L's
  body is a closure of M: a closure's environment never changes. A top-level function that calls an earlier one
  (`spectral`'s `eval_a_times_u` calling `eval_a`) is this case.

A known callee in another region is copied into the caller's region when it is small (its body, as reached from its
entry within its own region, up to 160 bytecode words; up to 6 callees and 480 words per region): it is lowered a second
time there, under its own pcs. Its raises, calls and calls into the runtime name those pcs, so the dispatcher and the
debug events see nothing new.

Returns do not need to know the callee. `RETURN` compares the return address with the region's own return points (up
to 4: those of its `APPLY1..3` and `PUSH_RETADDR`) and jumps to the one that matches; interp.c checks neither the stack
nor signals on a return, and neither does this. Anything else goes through the entry switch or the dispatcher.

### The machine state

The state is the interpreter's, so the runtime sees no difference:

- **The stack.** The OCaml stack of `Caml_state` (`stack_low` .. `stack_high`), with interp.c's return frames (code
  pointer, env, extra_args) and trap frames (handler, link offset, env, extra_args). Deep recursion grows it; an
  overflow raises `Stack_overflow` as ocamlrun does.
- **Registers.** In a region sp, accu, env and extra_args are IR registers. Around anything that can run the GC they are
  stored the way interp.c stores them: `Setup_for_gc` (accu, env and the pc pushed, `extern_sp` set) for an
  allocation, `Setup_for_c_call` (env and pc+1 pushed) for a primitive, and reloaded afterwards, so the GC sees every
  root and may move them.
- **Allocation.** `Alloc_small` is inline: the minor heap pointer of `Caml_state` moves down, and the slow path
  (`caml_alloc_small_dispatch`, which runs the minor GC, memprof and signals) is a call. A block of more than 256 words
  (`Max_young_wosize`) goes to the major heap through a helper, as in interp.c.
- **Writes.** `caml_modify` for every field and array store, with an inline fast path when the old and the new values
  are both immediate (there is nothing for the write barrier to do).
- **Closures.** `Code_val` is the address of the function's word in the code array; `RESTART`, `GRAB` and partial
  application build interp.c's closures (`ocrt_restart`, `ocrt_grab_partial`).
- **Primitives.** `C_CALL1..5` and `C_CALLN` call the C function the PRIM section names, directly. The primitive table
  that `ocamlc -custom` generates (`caml_builtin_cprim`, `caml_names_of_builtin_cprim`; libcamlrun leaves it to the
  link) is written to the data file. A few are inline, with the same results and the same exceptions
  (`Invalid_argument "index out of bounds"`) as their C definitions: `caml_array_get_addr`, `caml_array_set_addr`,
  `caml_array_get`, `caml_array_set`, `caml_array_unsafe_get`, `caml_array_unsafe_set` (the generic ones call C for a
  float array), `caml_ml_string_length`, `caml_ml_bytes_length`, `caml_string_get`, `caml_bytes_get`,
  `caml_bytes_set`, `caml_floatarray_get`, `caml_floatarray_set` and their unsafe forms, `caml_add_float`,
  `caml_sub_float`, `caml_mul_float`, `caml_div_float`, `caml_neg_float`, `caml_float_of_int`, the six float
  comparisons, and the float functions that are one libm call (`sqrt`, `exp`, `log`, `sin`, `cos`, `tan`, `atan`,
  `atan2`, `floor`, `ceil`, `fabs`, `pow`: the C primitive is that call and a box).
- **Methods.** `GETPUBMET` and `GETDYNMET` look the method up by binary search (`ocrt_getdynmet`); the interpreter's
  cache in the code array is not written.

### The stack cache and unboxed floats

Inside a basic block the top of the stack lives in IR registers, not in memory: the lowering keeps a map from stack
slot (a word offset from the sp register) to the register that holds it, and where the bytecode's sp is relative to
the sp register. A push, a pop or an `ACC` changes only that map, and a slot loaded once is not loaded again. The map is
written back (`canonicalize()`: the dirty slots stored, sp moved) at every point where the stack is handed on: before a
label, on every jump, call, return and exit to the dispatcher, and before the operations still lowered on memory as the
interpreter does them (`RESTART`, `GRAB`, `CLOSUREREC`, the trap frame operations, `RAISE`, `CHECK_SIGNALS`,
`C_CALLN`, the method lookups, `SWITCH` and the blocks of more than 256 words). A jump writes it back on its own path
only, so the fall-through path keeps it.

Where the GC, a primitive or a raise can see the stack without the block ending (the allocation slow path, a C call,
the bounds and division errors), the dirty slots are stored first and every cached slot is loaded back afterwards: the
GC moves blocks, and a callback can move the whole stack, so sp is recomputed from `extern_sp`. The map is the same on
both sides of such a call, so the code that follows does not care which side ran.

Floats are unboxed in the same span. `GETFLOATFIELD`, a float array read, the float primitives and `float_of_int`
leave a double in a register as accu, and a push keeps it unboxed in its slot. A float consumer (the arithmetic and the
comparisons, `SETFLOATFIELD`, a float array write, `MAKEFLOATBLOCK`) reads the double directly. Anything else boxes it
first: an operation that reads accu as a value, a slot read as a value (it stays boxed, so it is boxed once), and the
write-back at the end of the block. While a slot is unboxed its memory holds `Val_unit` for the GC. In `nbody` the
float temporaries of a loop body are never allocated. One visible difference remains: `==` between two reads of the
same unboxed float can be false where ocamlrun gives true (physical equality of floats is unspecified, and ocamlopt
differs from ocamlrun the same way).

### Backtraces

The executable ends with a bytecode trailer that holds the DBUG section of the input (none for a program without
`-g`), as an `ocamlc -custom` executable ends with its bytecode. The runtime's backtrace code opens its own executable
(`read_main_debug_info`), finds the debug events, and maps them to the code array, where every pc on the stack points:
`Printexc.print_backtrace` and the uncaught-exception handler under `OCAMLRUNPARAM=b` print the same "Raised at" and
"Called from" lines as ocamlrun (`progs/backtrace.ml`, compiled with `-g`).

## OxCaml

OxCaml's bytecode is OCaml 4.14's instruction set (the first 149 opcodes are the same) plus 11 instructions for effect
handlers and mixed blocks, on an OCaml 5 runtime (fibers, domains). `ocaml_lower` reads the flavor from the exec magic
(`Caml1999X595`) and `scripts/ocaml-build.sh` from `ocamlc -version` (`+ox`); the program is linked with
`tools/ocamlbc/runtime/ocamlrt_ox.c`, OxCaml's `libcamlrun.a` and `ocamlc -config-var bytecomp_c_libraries`
(`-lpthread`). What differs in the lowered code:

- **Caml_state** is thread-local (one per domain), so the dispatcher passes it to each region in `st[5]`.
- **The stack** is the current fiber's: `Caml_state->current_stack`, whose `sp` is where C calls and the GC find it,
  whose threshold is `Stack_threshold_ptr` (the same offset from every stack, computed once), and whose top
  (`Stack_high`) is its handler. A `RETURN` that reaches the top of a fiber's stack returns to the parent fiber, into the
  handler's value case: the region leaves with a status, and the dispatcher does what interp.c's `do_return` does.
- **Traps** are linked by `trap_sp_off`, an offset from `Stack_high`; `1` means none in this fiber, and a raise then
  goes to the fiber's exception handler on the parent stack.
- **Signals and the GC**: interp.c's interrupt check is `young_ptr < young_limit`, and after a C call
  `caml_update_young_limit_after_c_call` when `action_pending` is set; the lowered code does the same.
- **Atoms** are `caml_atom(tag)`; closures carry OxCaml's `Make_closinfo` (with the `is_last` bit).

The new instructions (`PERFORM`, `CONTINUE`, `CONTINUETERM`, `DISCONTINUE`, `DISCONTINUETERM`,
`DISCONTINUE_WITH_BACKTRACE` and its TERM form, `REPERFORMTERM`, `WITH_STACK`, `WITH_STACK_PREEMPTIBLE`,
`MAKE_FAUX_MIXEDBLOCK`) end their region: the dispatcher runs each one as interp.c does (allocating and switching
fiber stacks, moving continuations) and goes on at the code pointer it leads to. A resumed continuation returns to the
instruction after its `PERFORM`, which is an entry of its region. `caml_bytecode_interpreter` is defined in place of
interp.c's, with interp.c's two exception contexts (synchronous and asynchronous). The runtime is linked in APPENDED
mode, so `-g` backtraces read the trailer as with 4.14.

Unboxed types and mixed records (`float#`, `int64_u` fields: `MAKE_FAUX_MIXEDBLOCK`) and `local_` values (bytecode
puts them on the heap) need nothing more. `progs-ox/effects.ml` (deep handlers, nested handlers that forward an effect,
`discontinue`, an exception leaving a fiber, generators resumed from outside their handler, `Effect.Unhandled`, 20,000
fibers, 200,000-deep recursion inside a fiber) and `progs-ox/oxfeat.ml` run only with OxCaml; the 19 programs of
`progs/` run with both.

Building OxCaml needs OCaml 5.4, dune and menhir 20231231 first, then `autoconf && ./configure && make install` in a
checkout of github.com/oxcaml/oxcaml (a long build). Not checked: domains (`Domain.spawn` fails with
"failed to allocate domain" under OxCaml's own ocamlrun in the container this was written in) and systhreads (a shared
stub library, refused like `unix`).

## Tests

`tests/ocamlbc/run.sh` compiles each `progs/*.ml` with ocamlc (a first line `(* FLAGS: ... *)` gives its options),
runs the bytecode with ocamlrun (the one next to that ocamlc) and the native executable built from the same bytecode,
with arguments and `progs/NAME.stdin` when it exists, and compares standard output, standard error and the exit
status. With `OCAMLC` naming OxCaml's ocamlc it runs `progs-ox/*.ml` as well (see "OxCaml"):

| Program | What it exercises |
| --- | --- |
| `basics` | integer division and shifts, `Int32`/`Int64`/`Nativeint`, floats, `Printf` formats, strings, lists |
| `closures` | partial and over-application of curried functions (`GRAB`, `RESTART`), closures, mutual recursion, optional arguments, a 10-million-step tail loop |
| `exceptions` | `try`, exceptions from C primitives and the runtime (`Not_found`, `Invalid_argument`, `Division_by_zero`), `Fun.protect`, a raise through 10,000 frames, `raise_notrace` |
| `gc`, `bench_trees` | `Map`, `Hashtbl`, `Buffer`, sorting, `Gc.compact`, weak arrays, binary-trees: the minor and major GC while regions hold values |
| `deep` | non-tail recursion 500,000 deep: the OCaml stack grows under lowered code |
| `data` | records, variants, inline records, polymorphic variants, float records and arrays, `lazy`, `Bytes` |
| `objects` | classes, inheritance, virtual and overridden methods, immediate objects (`GETPUBMET`) |
| `callbacks` | `at_exit`, `Gc.finalise`, `Format`: callbacks from C into regions |
| `arrays` | the inline primitives, their bounds errors, generic arrays of floats and of boxed values |
| `bench_nbody`, `bench_spectral` | float arithmetic, mutable float records, float arrays |
| `floats` | unboxed floats: captured by closures, stored in tuples and arrays, live across a raise and a handler, across minor collections; the libm primitives, float comparisons with NaN |
| `backtrace` | `-g`: `Printexc.print_backtrace` and the uncaught-exception backtrace |
| `marshal` | `Marshal` of data and of a closure (`Marshal.Closures`: the code pointer is an offset into the code array, checked against its digest) |
| `stackoverflow` | unbounded recursion raises `Stack_overflow` at the OCaml stack's limit |
| `uncaught`, `exitcode`, `stdin` | the fatal error message and status 2, `exit 7` with buffered output, `stdin`, `Sys.argv` |

The driver checks: `nfcxx multi/stack.ml multi/main.ml` (an interface `stack.mli` next to its unit), `-c` and a `.c`
input refused with status 2, an ocamlc syntax error with status 1, `nfcxx -g` (the uncaught exception's "Raised at"
line under `OCAMLRUNPARAM=b`), `--emit-ir`.

## Performance

Instructions executed (valgrind's callgrind, the whole process), the same bytecode for each Path B column, ocamlopt
without flags:

| Program | Path B, stack cache only | Path B, known callees | ocamlopt |
| --- | --- | --- | --- |
| `bench_nbody` (200,000 steps) | 380 M | 380 M | 162 M |
| `bench_spectral` (n = 300) | 1,149 M | 559 M | 178 M |
| `bench_trees` (depth 16) | 5,877 M | 2,441 M | 840 M |
| `fib 35` | 3,241 M | 1,367 M | 299 M |

In wall time (4-core x86-64 container, best of three, ocamlrun / Path B / ocamlopt) that was 0.40 / 0.020 / 0.012 s
for `nbody`, 0.13 / 0.053 / 0.013 s for `spectral`, 0.40 / 0.30 / 0.11 s for `trees` and 0.25 / 0.13 / 0.04 s for `fib`
before the known callees. Wall time in the container moved by more than these differences between runs, hence the
counts.

Float code inside a function is close to ocamlopt (`nbody`). Calls between known functions are jumps (see "Known
callees"), but they keep the bytecode's calling convention. Arguments, the return address, env and `extra_args` go
through the OCaml stack in memory, `extra_args` tagged. A `RETURN` checks for over-application and reloads all of it,
and a float crosses a call boxed. A call to an unknown closure still goes through the entry switch or the dispatcher.
`fib` and `trees` are almost only calls: about 45 instructions per call against ocamlopt's 10. Closing that needs
arguments in registers and the callee's arity known at the call. That means recovering function boundaries and
arities from the bytecode, or starting from ocamlc's Lambda instead of its bytecode. Neither is built.

A build takes longer than ocamlopt's: about 8 s for a program that uses `Printf` (24 IR modules on 4 cores), mostly
the emitter.

## Limits

- **OCaml 4.14 and OxCaml only**, as said above. Programs that need shared stub libraries (a DLLS section: `unix`, `str`,
  `threads` from `ocamlfind`, any library with C stubs loaded dynamically) are refused by name (status 3); only the
  primitives of libcamlrun are linked. Linking other stubs statically is not offered yet.
- **No debugger events.** `EVENT` and `BREAK` (only ocamldebug's instrumented code has them) are refused.
- The emitter's time grows faster than the size of its input, hence the split into modules (see "Regions").
