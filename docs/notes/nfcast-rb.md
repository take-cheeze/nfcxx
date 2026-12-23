# nfcast-rb: Ruby interpreted first, compiled later

`nfcast-rb` (`lib/ast/rb`) runs a Ruby program at once in an interpreter, and switches it to compiled code when a compile
is ready, keeping the compiled code in a cache on disk for the next run. It is the "interpret first, optimize later" form of
mrbbc (`docs/notes/mrbbc-pathb.md`), in the style of `nfcast` (`docs/notes/ast.md`): a tree of nodes that evaluate
themselves, with a tier that compiles behind it.

```
ruby  --mrbc_rb-->  bytecode  --mrbbc_lower-->  Path B IR  --nfcast-rb-->  runs now (interpreted)
                                                           \--pathb-qbe-emit, qbe, cc -shared-->  cache/<key>.so  (compiled)
```

## What is interpreted

Not the bytecode and not the Ruby source: the **Path B IR** that `mrbbc_lower` makes of the program, which is what the
compiled program is built from. That keeps every decision of the lowering (which sends are builtins, inline caches, the
precise GC's frames, rescue and ensure through `mrbbc_protect`) and the same runtime (`tests/mrbbc/runtime/mrbrt.c`). An
interpreted and a compiled program therefore give the same results by construction; the tests check that they do
(below).

The IR is low-level: functions of statements (`let`, `set`, `store`, `if`, `goto`, `label`, `eval`, `return`) over
expressions (constants, registers, slot and global addresses, `offset`, `load`, calls, integer operators, and the double
operators of the word layouts' inline Floats). The interpreter (`nfcast_rb.cpp`):

- parses the module's S-expressions and builds a node tree for each function. Each node's `eval` returns its value in 64
  bits, normalized by its type (`bool` 0 or 1, `int` sign-extended, a `double` as its bits);
- numbers each function's registers densely. The IR's numbers are sparse: a parameter can be `%90000`;
- keeps a call's registers and slots on the C stack (`alloca`), and nothing that needs a destructor, because a Ruby raise
  is a `longjmp` through the runtime (`runtime_guard`) that crosses interpreter frames;
- calls the runtime's functions directly, found with `dlsym` in the host executable, which links the runtime with
  `-rdynamic`. Every argument is of the integer class: a call of up to 6 arguments goes through a pointer of its own
  arity, a longer one passes 16 words. A call with a double (`mrbbc_flt_box`) passes 6 words and 8 doubles, which System V
  puts in separate registers;
- keeps a double as its 64 bits, and evaluates the inline Float code (`i2f`, `fadd`, `fsub`, `fmul`, `fdiv`, `lt.f`,
  `le.f`) and the checked integer division (`cdiv`, `crem`) the lowering emits;
- reaches the module's own functions from C through trampolines: one C function per module function whose address the
  runtime gets. These are `mrbbc_user_call`, `mrbbc_user_yield`, and the bodies `mrbbc_protect` runs;
- rewrites each function's statements before it makes their nodes:
  - a register defined once as a constant address in the frame's slots disappears into the loads and stores that use it,
    and one defined once by a constant expression into its uses; an `if` on a constant keeps the block it takes;
  - a register defined once and read once, by a later statement of the same block, is replaced there by its expression
    when that keeps the order of memory effects: the expression may load only if nothing in between calls, and call only
    if it moves to the very next statement and that statement reads no memory first. So
    `(let %a (and %x 1)) (let %b (eq %a 1)) (if %b ...)` is one test, `(if (eq (and %x 1) 1) ...)`;
- makes nodes that specialize on the IR's shapes:
  - loads and stores at constant slot offsets, at a register plus a constant, and at constant addresses (a global's
    fields: `(offset @"g" k)` is folded) are single nodes;
  - comparisons and arithmetic have one node class per operator and operand shape (two registers; a register and a
    constant, also when the constant is on the left of a comparison; two operands read in place); two constants fold;
  - the small-integer tests `(eq (and X 1) 1)` and `(eq (and (and X Y) 1) 1)` are one node;
  - the commonest statements are templates over the expression they evaluate, held by value, so that the statement and
    its expression are one call: a register's assignment, a store, an `eval` of a call, a branch, and the pairs
    `(let %r E) (if %r ...)` and `(let %r (load ...)) (if C ...)` where C reads `%r`;
  - a call's arguments that are registers, constants, slot addresses or loads are read in place, without a call of a node.

## Control flow

A function's statements are linked, not listed (`Builder`, "control flow"). Each statement does its work and then
tail-calls the statement after it: its `next`, or the first statement of one arm of a branch. An `if` is such a branch, a
forward `goto` is no statement at all but the links that lead to its label, and labels may be anywhere, also inside an
`if`'s blocks. A backward `goto` is a `Goto` node: it returns its target to `exec_top`'s loop, which runs the chain from
there, so `Goto::run` and `exec_top` are where every loop goes round. `Goto::run` is a loop's back-edge: the point of
on-stack replacement (below). A `return`, or the end of the function (`End`),
returns null and the call ends. A statement runs through its `step`, a function pointer of one type
(`Stmt* (*)(Stmt*, Frame&)`) that the statement's class sets, and a step tail-calls the step of the next statement with
`[[clang::musttail]]` (`NFCAST_RB_TAIL`): clang makes that a jump at every optimisation level or refuses to compile. A
virtual `exec` could not do this, since the callee's `this` differs from the caller's. GCC has no `musttail`, so there the
chain is a chain of jumps only with the sibling-call optimization the build asks for (`-foptimize-sibling-calls`);
without it, it is a recursion as deep as the statements between two backward gotos.

A call's slots are zeroed on entry except the register frame and the GC record, which `mrbbc_gc_enter` sets, the rule of
the C emitter (`scripts/pathb-c-emit.rb`).

## The compiled tier

The host (`nfcast_rb_main.cpp`, built by `scripts/nfcast-rb-build.rb` into `build/nfcast-rb/nfcast-rb`, with a stamp of its
inputs beside it) runs `nfcast-rb [--check] [--progname=NAME] PROGRAM.ir [ARGS...]`. `--progname` makes NAME the program's
`$0` (and the name its uncaught errors start with) in place of the IR's path. `--check` only loads the IR and says whether the
interpreter takes it. Its compiled tier:

- **The cache.** An entry is a shared object named by a 128-bit digest of the IR text, the emitter, QBE, the assembler,
  the C compiler and the host executable. The default directory is `${XDG_CACHE_HOME:-~/.cache}/nfcast-rb` (`NFCAST_RB_CACHE`). It is
  made 0700, and one that another user could write to is refused: the program then runs interpreted. An entry is written
  under a temporary name and renamed into place, so a reader sees a whole object or none.
- **The compile** is the compiled program's own back end:
  - `pathb-qbe-emit` (the native `build/mrbbc-scripts/pathb-qbe-emit`, or `scripts/pathb-qbe-emit.rb` on `scripts/mrb.rb`
    when that is not built);
  - then `qbe`;
  - then, on x86-64 Linux, `qbe-as` (`docs/notes/pathb-qbe-as.md`; `scripts/nfcast-rb-build.rb` builds it) and `ld -shared
    -Bsymbolic`: 7 ms where `cc -shared` takes 18 for a small program (65 KB of assembly), 24 ms for 84 with 1.5 MB. `cc -shared
    -Wl,-Bsymbolic` does both when `qbe-as` is not built or refuses the file, when `CC` is set, with `NFCAST_RB_AS=cc`, and on
    other hosts (on arm64 Linux `NFCAST_RB_AS` can name a `qbe-as`). QBE's code is not position-independent; `-Bsymbolic` binds the object's references
    to its own functions inside it, so the link accepts the PC-relative references.

  The object calls the runtime in the host, which exports it.

  Where the time goes (x86-64, 4-core VM), for `fib` (the program and the runtime's helpers: 65 KB of assembly) and for 300 methods with
  a block each (17 MB):

  | | `pathb-qbe-emit` | `qbe` | `qbe-as` | `ld` |
  |---|---|---|---|---|
  | `fib` | 29 ms | 18 ms | 2.9 ms | 2.3 ms |
  | 300 methods | 8.4 s | 5.0 s | 0.21 s | 0.014 s |

  `qbe` took twice that before `scripts/setup-qbe.sh` built it with `-O2`. Loading `qbe-as`'s object in the host without `ld` (as qbemir
  does for inline asm) would save at most the last column, about 1 ms of it `ld`'s own work and the rest starting it, so it is not done.
- **The text between the stages** (IR text, QBE's IL, assembly) costs about a fifth to a quarter of the compile, so a binary form of all
  three saves less than that (it is written and read too). Measured with timers in the emitter and in QBE, ms:

  | | `fib` | 300 methods |
  | --- | ---: | ---: |
  | IR read by the emitter (tokens, forms) | 6.2 | 1,560 |
  | IL joined and written (each line's formatting is in the translation, not counted) | 1.4 | 390 |
  | IL parsed by `qbe` (4.4 and 1,080 before its parser was made faster) | 2.1 | 390 |
  | assembly printed by `qbe` | 0.5 | 130 |
  | assembly read by `qbe-as` (at most) | 1.5 | 200 |
  | text, of the whole | 12 of 45 | 2,700 of 12,700 |
  | the emitter's translation, QBE's passes | 19 + 10.9 | 6,200 + 3,350 |
- **The modes** (`NFCAST_RB_TIER`):
  - `background` (the default). A program whose entry is cached runs compiled from its start. Otherwise it starts
    interpreted. After `NFCAST_RB_TIER_AFTER` interpreted calls of module functions (default 2000) it starts the compile
    in a detached process, in its own session; the loop back-edges the interpreter takes count with the calls, so a
    program that is one long loop compiles too. The interpreter watches for the object every 256 calls and back-edges.
    Once the object appears, each module function runs its compiled body from its next call, and a call already running
    in the interpreter moves to compiled code at its next loop back-edge (on-stack replacement, below). A program that
    ends before the compile does leaves the compile running, and the next run finds the entry.
  - `sync` compiles before the start when the entry is missing, as `scripts/mrbbc-run` does.
  - `off` only interprets.
- **The switch** happens at module function boundaries:
  - The interpreter calls a compiled function through its pointer.
  - The compiled code calls back into the interpreter only through the runtime's entries (`mrbbc_user_call`,
    `mrbbc_user_yield`), which the host forwards to the module, and through the trampolines it was given before the
    switch.
  - The object's inline caches (`mrbbc_sendicN`, `mrbbc_ivicN`) are its own copies. The two tiers cache independently;
    a cache is only an optimization.

`NFCAST_RB_SO=PATH` loads a given object instead of the cache. Add `NFCAST_RB_SO_AFTER=N` to switch to it after N
interpreted calls, or `NFCAST_RB_OSR_AFTER=N` after N loop back-edges, at a chosen point; the tests use these.
`NFCAST_RB_STATS=1` prints at exit the interpreted and compiled call counts, the back-edges the interpreter took and the
on-stack replacements. `nfcast-rb --compiled-ir PROGRAM.ir` prints the module the tier compiles.
`NFCAST_RB_VERBOSE=1` says when the tier compiles and when it switches. `NFCAST_RB_PRINT_VALUE=1` prints
the program's value the way mruby's `p` does (`tests/mrbbc/runtime/driver.c`).

`MRBBC_WORLD_DUMP=PATH` (with `MRBBC_WORLD_DUMP_AT=Owner#name`) takes the world dump
([mrbbc-world-dump.md](mrbbc-world-dump.md)). The program runs interpreted, with the tier off. The interpreter reports
the start of each method body `mrb_mN` to the runtime (`set_enter_hook`), and the runtime writes the dump when the entry
starts.

## On-stack replacement

A call that is running in the interpreter when the compiled object arrives moves to compiled code at its next loop
back-edge, and the compiled code finishes the call. Without it a loop stays interpreted until its call returns, and the
top-level program (`mrb_irep_0`, called once) never switches in the run that compiles it.

The compiled object has an entry for it: for each function with a loop (a backward `goto`), the tier adds to the module it
compiles a function `NAME__nfcast_osr(slots, regs, label)`, made from the function's IR (`nfcast_rb::osr_ir`,
`nfcast_rb_osr.inc`) and compiled by the same emitter, QBE and `cc` as the rest. The interpreter calls it at the back-edge
with its frame, and returns its result as the call's:

- **The slots are the interpreter's.** This is the crux. The call's GC frames (`$"gcf"`, `$"frame"`) were linked into the
  precise GC's chain by address (`mrbbc_gc_enter`, `mrbbc_method_enter`) at the call's start, in the interpreter's slot
  memory. The entry has no slots of its own: each `$"slot"` of the body is `(offset slots K)`, K being the slot's offset in
  the interpreter's layout. The compiled continuation goes on with the same memory, unlinks the frame itself
  (`mrbbc_gc_leave`) and returns. The interpreter's frame stays on the C stack below it (the entry is called from the
  `Goto` node), so the memory lives as long as the continuation. Nothing is copied or registered again.
- **The registers come from the interpreter's array.** The entry is made from the IR as written, not as the Builder
  rewrote it. It declares each register the interpreter keeps, loaded from `regs` at its dense number (8 bytes each);
  each `let` of it in the body becomes a `set`. A register folded into a slot address or a constant expression is that
  address or expression. A register local to a stretch of straight code is left alone: it appears only after its
  `let`, in the rest of the `let`'s block, before the block's next label. An entry at a label starts before such a
  `let`. The registers the Builder substitutes into their one use, which the interpreter does not keep, are among these:
  it never moves an expression past a label.
- **It starts at the loop header**: the Builder's number of the label selects a `goto` to it. The entry has a `goto` for
  each label that a later `goto` in the text goes to, a superset of the labels of the `Goto` nodes, which call it.

A raise is a `longjmp`, which crosses the compiled continuation and the interpreter's frame below it as it crosses any
frames; a `rescue` or `ensure` in the function is the runtime's `mrbbc_protect` around a body that is a module function of
its own, which switches at its call or its own back-edge. A recursive function switches in each interpreted frame that
reaches a back-edge.

The cost is in the compile. Each function with a loop is emitted twice. On the suite's largest program
(`ensure_several`, 23 functions with loops), the compiled module goes from 250 KB of IR to 435 KB, and the compile
(emitter, QBE, `cc -shared`) from 0.21 s to 0.37 s. Should the emitter refuse an entry, the tier compiles the module
without them (the program then switches at calls only); `tests/nfcast-rb/run.sh` checks that it never has to.

## Speed

One measurement with the host compiler, on a program of `fib(27)` and a 300,000-iteration `while` loop (about 635,000
calls of module functions):

| run | time |
| --- | --- |
| nfcast-rb, interpreted (`NFCAST_RB_TIER=off`) | 0.14 s (0.33 s before the control flow and node changes below) |
| nfcast-rb, first run (`background`: interpreted, then compiled once ready) | 0.19 s |
| nfcast-rb, `sync` first run (compiles before the start) | 0.07 s |
| nfcast-rb, a cached run (compiled from the start) | 0.02 s |
| mruby 4.0 (`build/mruby-tool/bin/mruby`) | 0.04 s |
| CRuby 4.0 | 0.08 s |

(The tier rows are as measured before the interpreter's changes.)

`tests/nfcast-rb/bench.sh` times the interpreter on four programs of `tests/nfcast-rb/bench` against mruby's VM: best of 5,
wall-clock, the load of the IR included, on one machine (x86-64, GCC 13):

| program | what it does | before | now | mruby 4.0 |
| --- | --- | --- | --- | --- |
| `fib_loop` | `fib(27)` and a 300,000-iteration `while` loop | 0.326 s | 0.137 s | 0.047 s |
| `objects` | 150,000 rounds of small methods, attribute readers and writers, `Vec.new` | 0.462 s | 0.216 s | 0.069 s |
| `blocks` | `each`, `map`, `select`, `each_with_index` and `Hash#each` over 2,000 elements, 30 times | 0.103 s | 0.047 s | 0.041 s |
| `strings` | 60,000 interpolations and appends | 0.074 s | 0.057 s | 0.025 s |

"Before" is the interpreter of a list of statements per function, each statement a virtual call that returned how control
left it, and each expression another (with the Float support of 4686b2cfd). What paid, measured on `fib_loop` (wall-clock;
callgrind's instruction counts in parentheses):

| change | time | instructions |
| --- | --- | --- |
| before | 0.33 s | 3.53 G |
| linked statements (forward gotos and ifs as links), statement templates over a by-value expression, the rewriting (slot and single-use registers), calls by arity | 0.19 s | 1.39 G |
| constant folding (registers, operators, ifs), constants on the left, shift and xor nodes, call nodes per result type | | 1.21 G |
| load-and-test branches, the two-register small-integer test, arguments read without a branch, substitution past lets | | 1.17 G |
| loads at constant addresses, operands read in place for any operator | 0.14 s | 1.16 G |
| statements tail-call the next (only a backward goto returns to the loop) | 0.137 s (7%) | 1.16 G |

Tried and dropped, as no faster within the noise (±5%): pairing adjacent straight-line statements into one node, masked
tag tests and more operand kinds (a byte load, a load through a loaded pointer).

The interpreter is now 1.1 to 3 times slower than mruby's VM. What is left is mostly the count of statements: the IR
spells out each Ruby operation's fast path (a fixnum test, the operation, an overflow test, the store of the result, the
Float path), about 3.5 times as many statements as mruby runs opcodes on `fib_loop`, and each call of a Ruby method is
seven calls of the runtime (`mrbbc_method_enter`, `mrbbc_bind`, two `mrbbc_find_ic`, two `mrbbc_unwind_check`,
`mrbbc_gc_leave`) that the compiled code makes too. The design leaves speed to the tier.

A long loop at the top level, `while i < 20_000_000; s += i & 7; i += 1; end` (no call in the loop), best of 3:

| run | time |
| --- | --- |
| nfcast-rb, interpreted (`NFCAST_RB_TIER=off`) | 1.87 s |
| nfcast-rb before on-stack replacement: every run interpreted (the loop alone did not start the compile) | 1.91 s |
| nfcast-rb, first run (`background`: the loop moves to compiled code after about 350,000 iterations) | 0.13 s |
| nfcast-rb, a cached run | 0.08 s |
| mruby 4.0 | 0.87 s |

The back-edge's count and test in `Goto::run` cost the interpreter about 1% here (1.87 s to 1.98 s against 1.85 s to
1.89 s without them), the worst case: a loop of a few statements.
The interpreter's job is to start at once and run while the compile happens. On the suite's largest program
(`ensure_several`, 250 KB of IR), mrbc_rb plus the lowering take 0.22 s. The compile (emitter, QBE, `cc -shared`) takes
0.25 s more. The interpreter parses that IR and runs the whole program in 0.016 s.

## Several modules and run-time definitions

nfcpoly's Ruby language (`lib/poly/nfcpoly_rb.cpp`, `poly.md`) evaluates snippets one after another in one interpreter, which is a
World: it is built on what this section describes. A later
snippet calls the methods of an earlier one, and reopens and subclasses its classes. C++ defines classes and functions
at run time, and calls Ruby by name. mrbbc lowers a closed program, so these are the parts it lacked.

**What was already open.** Symbols are interned by name in the runtime. A module's static string of a name is only its
lookup key, and a lookup compares the text when the address is new. Classes, constants and globals are found by name at
run time: `mrbbc_class` of a class that exists reopens it, and a superclass is a constant read. Instance variables are
looked up by name too. So two modules that both name `Vec` and `@x` share one class and one variable.

**Method numbers.** A closed program numbers its methods 0..N-1 and its blocks 0..M-1. The runtime's method entries
(`MDef`) carry these numbers, and one dispatcher (`mrbbc_user_call`, `mrbbc_user_yield`) per program switches on them. A
module is lowered with `mrbbc_lower --module=METHOD_BASE,BLOCK_BASE` (`LowerOptions::module_mode`). Its numbers start at
the bases: functions are `mrb_m<base+i>` and `mrb_b<base+j>`, and its dispatchers switch on its own range only. The
loader (`nfcast_rb::World`) gives each module the bases the last one ended at, so the numbers of all modules are
distinct in the one runtime. All modules share the runtime's 14-bit method numbers below `MRBBC_NATIVE_ID_BASE` (16384).
Native methods keep their numbers above that.

**The open dispatch.** A call site already looks the name up at run time (`mrbbc_find`, `mrbbc_find_send`, its inline
cache), branches on the numbers of the program's methods of that name, and sends a native method's number to
`mrbbc_native_user_call`. In module mode:
- a send of a name the module defines nowhere is not refused. It is lowered as a native method's call is: a lookup, then
  the runtime's dispatch;
- after the module's own branches, every site (sends, self sends, `super`, `new`'s `initialize`) passes any number
  outside the module's range to `mrbbc_native_user_call`;
- `initialize` is always such a name, since an earlier module or C may define it.

The runtime sends a number below `MRBBC_NATIVE_ID_BASE` to a module hook (`mrbbc_set_module_hook`). The World installs
that hook and routes the number to the module whose range has it. It also defines the process's `mrbbc_user_call` and
`mrbbc_user_yield`, which route a number or a block's number the same way. A block value made by one module and yielded
to by another goes through the runtime's `mrbbc_yield` into the block's own module. The names that the module does not
define but the runtime has (the methods of every class and of Object, from `mrbbc_each_method_name`) go to the lowerer as
`--native-methods`. They then take the native path everywhere a native name does, including self calls and the
builtin-name checks.

**What changes where.**
- The lowerer (`tools/mrbbc`): the bases, module mode's open sends, the guarded runtime dispatch, the `--module` and
  `--native-methods` options. Without `--module` the output is byte-for-byte what it was: all 1108 programs of
  `tests/mrbbc/lower` (values and runtime errors) lower to identical IR.
- The runtime: the module hook. `mrbbc_each_method_name` lists the names that the runtime's classes, Object and the
  reopened core classes define. `mrbbc_run_status` can nest: a load inside a running method keeps the outer stack base
  and entry. With the hook unset, which is a closed program, nothing changes.
- nfcast-rb: a function knows its module (`Fn::mod`), so the call and on-stack replacement paths no longer use one global
  module, and several modules load into one process. The trampolines stay global.
- `nfcast_rb::World` (`nfcast_rb_world.hpp`). `eval` compiles source as the next module through a `Compiler`, loads it,
  and runs its top level once. It returns the last value, or the error: a syntax error, a refused construct, or the
  exception the top level raised. Definitions made before such a raise stay. `call` and `send` call a method by name
  from C. A name with no program or native method runs the runtime's builtin through a prelude module the World loads
  first: `__nfcast_send<N>`, a `__send__` of the name; `__nfcast_m_<name>` for the few builtins `__send__` does not
  reach. The prelude also defines `ScriptError < Exception` and `SyntaxError < ScriptError`.
- The mruby compatibility layer (`mruby_host.h`) adds the embedding calls nfcpoly uses:
  - `mrb_open`/`mrb_close`, with `kernel_module` (Object) and `ud`;
  - `mrb_ccontext` and `mrb_load_nstring_cxt`, through a load hook. An error leaves the exception in `M->exc`;
  - `mrb_exc_get`, `mrb_exc_new_str`, and `mrb_exc_raise` of an exception object, which keeps the object;
  - `mrb_proc_new_cfunc_with_env`, `mrb_proc_cfunc_env_get`, `MRB_METHOD_FROM_PROC` and `mrb_define_method_raw`;
  - `mrb_true_p`, `mrb_false_p`, `mrb_immediate_p` and `MRB_TT_CDATA`;
  - a funcall hook for names neither a program nor the layer has.

  `nfcast_rb_mruby.hpp` installs both hooks for a World.
- A C interface (`nfcast_rb_capi.h`: `nfcast_rb_open`, `nfcast_rb_eval`, `nfcast_rb_send`, `nfcast_rb_collect`) over the one
  World of a process, for a host whose C++ is not the library's: nfcpoly's Ruby links the World as a shared library built by the
  system's c++ (`scripts/setup-poly-rb.sh`) and calls only these from code nfcxx compiled.
- `x.call(...)` of a value that is not a block (`mrbbc_call_any`) runs a `call` method defined at run time, a native method
  or another module's, when the receiver has one (a closed program lowers `call` that way only when it defines none).
- `eval` keeps the module of each source it ran (with the external names it was compiled for): the same source again runs that
  module's top level again instead of compiling another module. A host that evaluates one snippet in a loop does not grow.

**The compile step.** `PipelineCompiler` runs `mrbc_rb` and then `mrbbc_lower --module` as programs. It stands in for a
compiler built into the host: an in-process mrbc_rb and lowerer implement `Compiler::compile` with the same request (the
source, the bases, the external names) and give the IR text back. A module's IR stays loaded. A later module can be
compiled too: with `NFCAST_RB_WORLD_TIER=background` or `sync` the World gives each module the compiled tier
(WORLD_TIER in `nfcast_rb_world.hpp`). `sync` compiles every load first, which is slow for a game's hundred scripts;
`background` compiles only the modules that run hot, one at a time.
With `NFCAST_RB_IR_CACHE=DIR`, `PipelineCompiler` keeps each request's IR in `DIR` and runs neither program for the same
one again (IR_CACHE in `nfcast_rb_world.hpp`). Entries are never removed.

**A compiled module.** `World::adopt` takes a module compiled ahead of time and linked into the host, such as an engine
that the loaded sources subclass and override (AOT_MODULE in `nfcast_rb_world.hpp`). It is lowered in module mode, so its
calls pass other modules' numbers on; a closed program cannot be adopted.

**Limits.** These hold for the World only.
- One World per process.
- 16384 method numbers across all modules.
- A module without the keyword dispatcher gets keyword arguments as a trailing hash.
- A name both builtin and defined later than a module's compile is the builtin at that module's call sites.
- Exceptions cross C++ frames as the runtime's longjmp: a C++ function between a raise and its rescue is not unwound.
  The mruby layer compiled with `NFCX_MRUBY_CXX_EXCEPTION` (nfcpoly's) throws in C++ code instead: `mrb_raise` there, and the
  error of a protected `mrb_funcall` or `mrb_yield`, is a C++ exception (`nfcx_cxx_raise`), and a native method's C++ runs
  inside a `try` and raises into the runtime after it returned (`mruby.h`).
- The layer keeps the runtime's objects past `mrb_close`. A C data object's `dfree` runs when the collector frees it,
  not at close.

## Tests

- `MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh` runs the whole lowering suite in the interpreter, against the same
  references as the compiled programs. That is 687 value programs and 384 runtime errors. The host for this is built
  without libuv (`NFCAST_RB_UNHOSTED=1`), as the suite's programs are.
- `tests/nfcast-rb/run.sh` runs each value program of the suite several ways and requires the same output and status from
  each: interpreted, compiled by `sync`, compiled from the cache (with no interpreted call), switched to compiled after
  1, 3 and 10 interpreted calls, and switched at the 1st and the 5th loop back-edge (on-stack replacement). It checks
  that each compiled object has all its on-stack replacement entries. Then it checks:
  - on-stack replacement in a program of loops at the top level and in methods (`while`, `until`, `loop`, `each`), with
    locals, objects, strings and a hash computed across the switch, and a raise rescued and an `ensure` run after it,
    switched at 14 points across its loops; and a long top-level loop whose first run moves to compiled code once the
    background compile is done;
  - the background switch on a long `fib(30)`;
  - one cache entry per IR, and no leftover temporary files;
  - the refusal of a world-writable cache directory;
  - several modules in one runtime (`tests/nfcast-rb/multi.sh`, `world_test.cpp`), through the mruby API as nfcpoly
    calls it:
    - two loads that share a class: the second calls, reopens and subclasses it (with `super` into the first);
    - a C++ function with an environment, and a C data class, called from Ruby;
    - `mrb_funcall` of Ruby methods and of builtins, and `World::call`;
    - a Ruby raise caught in C++ (`mrb_protect_error`, `World::call`, a load's `M->exc`);
    - a C++ raise rescued in Ruby by its class and by its superclass, and one out of a load as the same object;
    - a syntax error, and a raising top level whose definitions stay.

The mixed runs found a runtime bug, fixed here, that the compiled programs only hid. `alias_method` with a String name kept
a pointer to a stack buffer as the method entry's name and the symbol table's; the same held for
`private_class_method`'s String form. A later deep call overwrote the buffer. Now both copy the name
(`persist_name`). `tests/mrbbc/lower/meta_alias_string_kept.rb` fails on the old runtime in the ordinary compiled suite.

## Limits

- `MRBBC_VALUE=8` only, and an x86-64 or AArch64 System V host: the calls pass every argument as an integer word.
- The program comes as IR. `mrbc_rb` and `mrbbc_lower` make it; nfcast-rb does not read Ruby itself. `scripts/mrbbc-run`
  makes the IR of a script and runs it here while the script's native build goes on (`mrbbc-run.md`).
- On-stack replacement happens at loop back-edges only. A long call without a loop of its own (one that spends its
  time in a call of the runtime, or in a block it yields to) stays interpreted until it returns; the calls it makes
  switch. A loop that the Builder closes through a label's alias (a label right before a forward goto, reached again by
  a later goto) has no `Goto` node and does not switch.
- The interpreter does not specialize on values (no nodes that rewrite themselves at run time, no inlining). Its nodes
  specialize on the IR's shapes when they are made, because the IR has already resolved Ruby's dynamic operations into
  runtime calls with their own inline caches.
- The trampolines are global, 2048 of them for all the modules of a process (`NFCAST_RB_TRAMPOLINES` sets another number;
  nfcpoly's engine has 8192). A World takes about four a module.

## PHP on nfcast

The interpreter is not tied to mrbbc's IR: it runs any Path B module whose functions take and return words, and
`tools/phpfe`'s lowering is one. `tools/phpfe/nfcast/nfcast_php_main.cpp` (`nfcast-php`) loads a PHP file lowered by
`php_lower --id 0`, and the runtime's PHP preludes (`spl`, `reflection`, ... lowered with `--id NAME`), against the PHP
runtime (`build/phpfe/phprt.o`, linked `-rdynamic`), and runs it as the compiled program's `driver.c` does.
`tests/nfcast-php/run.sh` runs `tests/phpfe/run/*.php` so and compares stdout and the exit status with php's (93
programs); `NFCAST_PHP_CXX=./nfcxx` builds the runner and the interpreter with nfcxx (Path B or gcc back end).

What PHP needed of the interpreter:

- **Several modules in one process** (each prelude is a module of its own): a function knows its module, and a call
  goes to its callee's.
- **`_setjmp`**: phpfe's `try` is `(let %r int (call int &"_setjmp" BUF))` on a buffer from `phprt_try_push`, and a
  throw is a `longjmp` to it. The statement does not call `_setjmp`; it arms BUF in a C frame of the interpreter's own
  (`sj_frame`) that runs the rest of the call, so the frame is live when the runtime jumps back. A buffer armed again (a
  `try` in a loop) is re-armed in its owner frame, reached by a `longjmp` to that frame's `rearm`, so a loop does not grow
  the C stack. `_setjmp` and `_longjmp` are declared over word buffers, not through `<setjmp.h>`, whose declaration
  contradicts the one nfcxx's gcc back end gives EDG's exceptions.
- `(static)` and `(weak)` functions, `(extern)` globals and undeclared ones (both found with `dlsym`), `iconv`, `p2i`,
  `i2p`, a 64-bit `bitcast`, and `eq`/`ne` of doubles.
- The dispatch over node types (`special`) is a fold, not a recursion over a list of some 70 types, which is past EDG's
  instantiation depth.
