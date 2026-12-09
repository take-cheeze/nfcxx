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
  bits, normalized by its type (`bool` 0 or 1, `int` sign-extended);
- numbers each function's registers densely. The IR's numbers are sparse: a parameter can be `%90000`;
- keeps a call's registers and slots on the C stack (`alloca`), and nothing that needs a destructor, because a Ruby raise
  is a `longjmp` through the runtime (`runtime_guard`) that crosses interpreter frames;
- calls the runtime's functions directly, found with `dlsym` in the host executable, which links the runtime with
  `-rdynamic`. Every argument is of the integer class, so a call passes 6 words, or 16 for a longer one. A call with a
  double (`mrbbc_flt_box`) passes 6 words and 8 doubles, which System V puts in separate registers;
- keeps a double as its 64 bits, and evaluates the inline Float code (`i2f`, `fadd`, `fsub`, `fmul`, `fdiv`, `lt.f`,
  `le.f`) and the checked integer division (`cdiv`, `crem`) the lowering emits;
- reaches the module's own functions from C through trampolines: one C function per module function whose address the
  runtime gets. These are `mrbbc_user_call`, `mrbbc_user_yield`, and the bodies `mrbbc_protect` runs;
- folds the commonest shapes:
  - a register defined once as a constant address in the frame's slots disappears into the loads and stores that use it;
  - loads and stores at constant slot offsets are single nodes;
  - comparisons and arithmetic have one node class per operator and operand shape (two registers; a register and a
    constant);
  - the small-integer test `(eq (and X 1) 1)` is one node.

Labels are at a function's top level. A `goto` inside an `if` returns to the top-level loop, which resumes at the label. The
lowering puts some labels inside an `if`'s branches. Such an `if` is flattened into the top level: an `if` of two gotos,
then each branch at a label of its own.

## The compiled tier

The host (`nfcast_rb_main.cpp`, built by `scripts/nfcast-rb-build.rb` into `build/nfcast-rb/nfcast-rb`, with a stamp of its
inputs beside it) runs `nfcast-rb [--check] [--progname=NAME] PROGRAM.ir [ARGS...]`. `--progname` makes NAME the program's
`$0` (and the name its uncaught errors start with) in place of the IR's path. `--check` only loads the IR and says whether the
interpreter takes it. Its compiled tier:

- **The cache.** An entry is a shared object named by a 128-bit digest of the IR text, the emitter, QBE, the C compiler
  and the host executable. The default directory is `${XDG_CACHE_HOME:-~/.cache}/nfcast-rb` (`NFCAST_RB_CACHE`). It is
  made 0700, and one that another user could write to is refused: the program then runs interpreted. An entry is written
  under a temporary name and renamed into place, so a reader sees a whole object or none.
- **The compile** is the compiled program's own back end:
  - `pathb-qbe-emit` (the native `build/mrbbc-scripts/pathb-qbe-emit`, or `scripts/pathb-qbe-emit.rb` on `scripts/mrb.rb`
    when that is not built);
  - then `qbe`;
  - then `cc -shared -Wl,-Bsymbolic`. QBE's code is not position-independent; `-Bsymbolic` binds the object's references
    to its own functions inside it, so the link accepts the PC-relative references.

  The object calls the runtime in the host, which exports it.
- **The modes** (`NFCAST_RB_TIER`):
  - `background` (the default). A program whose entry is cached runs compiled from its start. Otherwise it starts
    interpreted. After `NFCAST_RB_TIER_AFTER` interpreted calls of module functions (default 2000) it starts the compile
    in a detached process, in its own session. The interpreter watches for the object every 256 calls. Once the object
    appears, each module function runs its compiled body from its next call. A call already running in the interpreter
    finishes there: there is no on-stack replacement. A program that ends before the compile does leaves the compile
    running, and the next run finds the entry.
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
interpreted calls, at a chosen point; the tests use this. `NFCAST_RB_STATS=1` prints the interpreted and compiled call
counts at exit. `NFCAST_RB_VERBOSE=1` says when the tier compiles and when it switches. `NFCAST_RB_PRINT_VALUE=1` prints
the program's value the way mruby's `p` does (`tests/mrbbc/runtime/driver.c`).

`MRBBC_WORLD_DUMP=PATH` (with `MRBBC_WORLD_DUMP_AT=Owner#name`) takes the world dump
([mrbbc-world-dump.md](mrbbc-world-dump.md)). The program runs interpreted, with the tier off. The interpreter reports
the start of each method body `mrb_mN` to the runtime (`set_enter_hook`), and the runtime writes the dump when the entry
starts.

## Speed

One measurement with the host compiler, on a program of `fib(27)` and a 300,000-iteration `while` loop (about 635,000
calls of module functions):

| run | time |
| --- | --- |
| nfcast-rb, interpreted (`NFCAST_RB_TIER=off`) | 0.33 s |
| nfcast-rb, first run (`background`: interpreted, then compiled once ready) | 0.19 s |
| nfcast-rb, `sync` first run (compiles before the start) | 0.07 s |
| nfcast-rb, a cached run (compiled from the start) | 0.02 s |
| mruby 4.0 (`build/mruby-tool/bin/mruby`) | 0.04 s |
| CRuby 4.0 | 0.08 s |

The interpreter is about 8 times slower than mruby's VM. Its nodes are a few machine instructions each, while mruby's
opcodes are whole Ruby operations; most of its time is spent in register assignments and conditionals. Folding the
slot-address registers and specializing the operators took it from 0.69 s to 0.33 s. The design leaves speed to the tier.
The interpreter's job is to start at once and run while the compile happens. On the suite's largest program
(`ensure_several`, 250 KB of IR), mrbc_rb plus the lowering take 0.22 s. The compile (emitter, QBE, `cc -shared`) takes
0.25 s more. The interpreter parses that IR and runs the whole program in 0.016 s.

## Tests

- `MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh` runs the whole lowering suite in the interpreter, against the same
  references as the compiled programs. That is 683 value programs and 383 runtime errors. The host for this is built
  without libuv (`NFCAST_RB_UNHOSTED=1`), as the suite's programs are.
- `tests/nfcast-rb/run.sh` runs each value program of the suite five ways and requires the same output and status from
  each: interpreted, compiled by `sync`, compiled from the cache (with no interpreted call), and switched to compiled
  after 1, 3 and 10 interpreted calls. Then it checks:
  - the background switch on a long `fib(30)`;
  - one cache entry per IR, and no leftover temporary files;
  - the refusal of a world-writable cache directory.

The mixed runs found a runtime bug, fixed here, that the compiled programs only hid. `alias_method` with a String name kept
a pointer to a stack buffer as the method entry's name and the symbol table's; the same held for
`private_class_method`'s String form. A later deep call overwrote the buffer. Now both copy the name
(`persist_name`). `tests/mrbbc/lower/meta_alias_string_kept.rb` fails on the old runtime in the ordinary compiled suite.

## Limits

- `MRBBC_VALUE=8` only, and an x86-64 or AArch64 System V host: the calls pass every argument as an integer word.
- The program comes as IR. `mrbc_rb` and `mrbbc_lower` make it; nfcast-rb does not read Ruby itself. `scripts/mrbbc-run`
  makes the IR of a script and runs it here while the script's native build goes on (`mrbbc-run.md`).
- No on-stack replacement: a long loop in one call stays interpreted until that call returns. The top-level program
  (`mrb_irep_0`) never switches in the run that compiles.
- The interpreter does not specialize on values (no rewriting nodes, no inlining). Its nodes specialize on the IR's shapes
  only, because the IR has already resolved Ruby's dynamic operations into runtime calls.
- One module per process: the trampolines are global, and there are 2048 of them.
