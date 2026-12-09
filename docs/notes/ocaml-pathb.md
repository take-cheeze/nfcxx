# OCaml to Path B IR (tools/ocamlbc)

Status: **first implementation.** OCaml programs compile to native executables through the Path B IR and QBE. The
input is the bytecode executable `ocamlc` (OCaml 4.14) writes; every instruction of it, the linked standard library
included, is lowered, and the program runs on OCaml's own runtime (`libcamlrun.a`: the GC, the primitives, the
startup). `tests/ocamlbc/run.sh` checks 18 programs whose standard output, standard error and exit status equal
`ocamlrun`'s, and the driver route.

```
./nfcxx prog.ml -o prog                     # the driver's .ml route (scripts/nfcxx-ocaml.rb), by scripts/ocaml-build.sh
./nfcxx a.ml b.ml main.ml -o prog           # several units, in link order; an a.mli next to a.ml is compiled first
./nfcxx --emit-ir prog.ml                   # print the IR (one module)
scripts/ocaml-build.sh prog.byte -o prog    # from a bytecode executable ocamlc already wrote (ocamlc -g for backtraces)
tests/ocamlbc/run.sh [NAME ...]             # the suite against ocamlrun (skips, exit 77, without ocamlc 4.14)
```

`apt install ocaml-nox` gives OCaml 4.14.1 on Ubuntu 24.04 and Debian 12. Another version is refused (status 3): the
opcode numbers, the trailer magic (`Caml1999X031`) and the runtime's layouts are 4.14's. OCaml 5 has another runtime
and is not taken.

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
        --scripts/pathb-qbe-emit.rb--> QBE IL --build/qbe/qbe--> assembly          (in parallel, one per module)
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

## Tests

`tests/ocamlbc/run.sh` compiles each `progs/*.ml` with ocamlc (a first line `(* FLAGS: ... *)` gives its options),
runs the bytecode with ocamlrun and the native executable built from the same bytecode, with arguments and
`progs/NAME.stdin` when it exists, and compares standard output, standard error and the exit status:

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

Wall time of one run in a 4-core x86-64 container (Ubuntu 24.04), the same bytecode for ocamlrun and Path B, ocamlopt
without flags:

| Program | ocamlrun | Path B | ocamlopt |
| --- | --- | --- | --- |
| `bench_nbody` (200,000 steps) | 0.40 s | 0.020 s | 0.012 s |
| `bench_spectral` (n = 300) | 0.13 s | 0.053 s | 0.013 s |
| `bench_trees` (depth 16) | 0.40 s | 0.30 s | 0.11 s |
| `fib 35` | 0.25 s | 0.13 s | 0.04 s |

(Best of three. Before the stack cache and unboxed floats, Path B took 0.16 s, 0.07 s, 0.49 s and 0.21 s.)

Float code inside a function is now close to ocamlopt (`nbody`). What remains is the bytecode's calling convention.
Arguments, return addresses and `extra_args` go through the OCaml stack in memory. Every call and return dispatches on a
code pointer known only at run time (the region's entry switch, or the dispatcher). A float crosses a call boxed
(`spectral` boxes the result of `eval_a` and the float reference it assigns on every iteration). `fib` and `trees`
are almost only calls, so they stay 3 to 4 times behind ocamlopt. Closing that gap needs direct calls between known
functions with arguments in registers: recovering function boundaries and arities from the bytecode, or starting from
ocamlc's Lambda instead of its bytecode. Neither is built.

A build takes longer than ocamlopt's: about 8 s for a program that uses `Printf` (24 IR modules on 4 cores), mostly
the emitter.

## Limits

- **OCaml 4.14 only**, as said above. Programs that need shared stub libraries (a DLLS section: `unix`, `str`,
  `threads` from `ocamlfind`, any library with C stubs loaded dynamically) are refused by name (status 3); only the
  primitives of libcamlrun are linked. Linking other stubs statically is not offered yet.
- **No debugger events.** `EVENT` and `BREAK` (only ocamldebug's instrumented code has them) are refused.
- The emitter's time grows faster than the size of its input, hence the split into modules (see "Regions").
