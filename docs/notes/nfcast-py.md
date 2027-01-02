# nfcast-py: an embeddable Python subset whose calls can stop anywhere

`lib/ast/py` is an interpreter for a subset of Python 3 written in plain C++17, the third frontend of the nfcast family
(`ast.md` for Lua, `nfcast-rb.md` for Ruby). It is made for one consumer first: rpg-maker-clone's Ren'Py interpreter
(`mruby-renpy`), whose Python today is a Python interpreter written in Ruby (`mruby-renpy/mrblib/expr.rb`). What that
consumer needs shapes the design:

- Ren'Py's Python runs in a namespace the host owns (the store) and calls host functions that **wait for the player**:
  `renpy.pause()`, `renpy.input()`, `renpy.call()`, a `Character` called as a function. The Python must stop in the middle
  of such a call, however deep in Python calls, loops, generators and `try` blocks it is, and continue frames later with
  the call's value. The Ruby interpreter does it with a Fiber per Python block.
- It must run on the same targets as the rest of rpg-maker-clone: the browser (wasm), the PSP and other 32-bit targets.
  So no `ucontext`, no threads, no `setjmp` coroutines and no C++ exceptions.
- Generators are common, and when CPython closes them matters: a generator dropped while paused runs its `finally` block
  at the statement that dropped it (reference counting), and games print or change state there.
- The host saves and rolls back the store: it must be able to walk values.

```cpp
nfcast::py::State S;
S.def_builtin("pause", S.native("pause", [](nfcast::py::State& S, const nfcast::py::CallArgs& a, void*) {
  return nfcast::py::NRes::suspend();    // the whole Python call chain stops here
}));
nfcast::py::Result r = S.exec("for i in range(3):\n    total = pause(i)\n");
while (r.status == nfcast::py::Result::Suspended)
  r = S.resume(r.task, nfcast::py::Value::integer(42));   // pause(i) returns 42
```

## Layout

| File | Contents |
| --- | --- |
| `nfcast_py.hpp` | the public API: `Value`, `State`, `Result`, `CallArgs`, `NRes`, `HostClass`, `Ref` |
| `nfcast_py_impl.hpp` | internals: the heap objects, code objects, frames, tasks, the opcodes, `StateImpl` |
| `nfcast_py_compile.cpp` | lexer (indentation, f-strings), recursive-descent parser to a tree, scope analysis, the compiler to bytecode |
| `nfcast_py_vm.cpp` | the evaluator: calls, returns, yields and exceptions between heap frames; operators, subscripts, attributes; tasks |
| `nfcast_py_obj.cpp` | strings, dicts, hashing and equality, `repr`/`str`, format specs and `%`, number parsing, the collector, the value API |
| `nfcast_py_lib.cpp` | the built-in types, functions and methods, the prelude (helpers written in Python), `State` setup |
| `nfcast_py_bytes.cpp` | bytecode images: writing and checking them |

Tests: `tests/nfcast-py/run.sh` (below). `NFCAST_PY_DIS=1` prints the bytecode of every compiled code object on stderr.

## Execution model

**Choice: bytecode run by one loop over heap-allocated frames**, not nfcast's tree of self-evaluating nodes.

nfcast's nodes evaluate their children by C++ calls, so the position inside an expression lives on the C stack. To stop
there and continue later without a C-stack continuation, every node would have to save its partial state and re-enter at
it (node re-entry): each node class gets a resume record and a second path through its evaluation, and the specializing
rewrites must carry those records across a node's replacement while an activation is stopped in it. CPS would allocate a
continuation per step. A compiled-to-bytecode loop has the property for free: between two instructions the whole state of
a Python activation is its frame (`Frame`: locals, value stack, pc, cells), a heap object.

So the source is parsed to a tree (the compiler's input only) and compiled to a stack bytecode. The loop runs the top frame
of a **task**. A Python call pushes a frame (linked by `back`) and the loop goes on in it; Python→Python calls never recurse
on the C stack, so depth is a count (`State::max_depth`, 1000 frames, `RecursionError`) and a PSP's small stacks are not a
limit. A return, a yield or an uncaught exception hands control to the caller frame through the callee's **RetKind**, which
says what the caller was doing:

| RetKind | Caller | On return | On yield | On exception |
| --- | --- | --- | --- | --- |
| `R_NORMAL` | a call | push the value | (not a generator) | raise in the caller |
| `R_INIT` | `Class(...)` running `__init__` | push the instance (`None` checked) | | raise |
| `R_GEN_NEXT` / `R_GEN_DEF` | `next(g)`, `g.send(v)`, `g.throw(e)`; `next(g, default)` | raise `StopIteration(value)`; push the default | push the value | raise |
| `R_FOR` | `FOR_ITER` over a generator | pop the iterator, jump out of the loop | push the value | raise |
| `R_SEND` | `SEND` (`yield from`) | replace the subiterator by the value, jump | push the value | raise at the `SEND` |
| `R_CLOSE` | `g.close()` | push `None` | raise `RuntimeError` (ignored `GeneratorExit`) | `GeneratorExit`/`StopIteration` give `None` |
| `R_FINALIZE` | the collector closing a dropped generator | nothing | reported, dropped | reported unless `GeneratorExit` |
| `R_FOR_DUNDER` | `FOR_ITER` over an instance (`__next__`) | push the value | | `StopIteration` ends the loop |
| `R_DISCARD` | `__setitem__`/`__delitem__` from an instruction | nothing | | raise |

A **generator** is a frame with no caller: calling a generator function binds the arguments into a new frame and returns
a `Gen` that holds it. Resuming links the frame under the resumer with the RetKind of how it was resumed; a yield unlinks
it. `send`, `throw` and `close` are the same resume with a mode. `yield from` is `SEND` in a loop with `YIELD_VALUE`; a
`throw()` or `close()` that reaches a generator paused inside `yield from` backs its pc up to the `SEND`, which hands the
exception (or the close) to the subgenerator first, as PEP 380 says. A `StopIteration` that leaves a generator becomes a
`RuntimeError` (PEP 479).

### Suspension

A native function returns `NRes::suspend()`. The call instruction has already popped its arguments; the task records how
the call's value is to be delivered (its RetKind) and stops: `Result::Suspended` with the task as the token. Nothing is on
the C stack. `State::resume(task, v)` delivers `v` as the call's value and runs on; `throw_into(task, type, msg)` raises at
the call; `abandon(task)` unwinds it with an internal `TaskAbort` that no `except` clause matches and no `__exit__` can
suppress, so only `finally` blocks and `with` exits run (they cannot suspend), then collects (below). A suspension inside a
generator stops the generator's frame and everything below it: the frames are linked while it runs.

What cannot suspend is Python called **from C**: a native that calls `State::call`, `__repr__`/`__str__`/`__eq__`/`__hash__`
and other dunders called from inside a built-in's C code (`print(obj)`, sorting instances). Those run in a nested task on the
C stack; a suspension there raises `RuntimeError: cannot suspend inside a nested call`. To keep the common cases suspendable,
a built-in that has to call Python does not call it from C: it **tail-calls** a helper written in Python (the prelude,
`kPrelude` in `nfcast_py_lib.cpp`) by returning `NRes::Internal` with a request the evaluator carries out as an ordinary call.
`sorted(xs, key=f)` computes the keys in Python (`_sort_key`) and sorts them in C; `sum`, `min`/`max` with a key, `any`/`all`,
`list`/`tuple`/`dict`/`set`/`str.join` over a generator, `map`, `filter`, `zip`/`enumerate` over generators are prelude
Python. Over lists, tuples, dicts, strings and ranges the same built-ins run in C. Operators on instances (`a + b`, `a[i]`,
`a < b`, `for x in obj`, `with`, properties) push the dunder's frame from the instruction itself and suspend like any call.

### Exceptions

An exception table per code object (as in CPython 3.11): ranges of instructions, the handler and the stack depth to cut back
to. A raise searches the current frame's table at the faulting instruction, innermost range first; without a handler the
frame is left and the search goes on in the caller, after its RetKind had its say. `finally` bodies are compiled twice, once
inline on the normal exits (fall-through, `return`, `break`, `continue`, which pause the enclosing ranges around the inlined
code) and once as the handler that re-raises. `except E as e` deletes `e` on every exit. A raise inside an `except` or
`finally` block sets `__context__`; `raise X from Y` sets `__cause__`. A traceback records each frame the exception left
(`Result::traceback`, outermost first) and keeps those frames alive, as CPython's traceback objects do.

## Values and the heap

A `Value` is 16 bytes: a tag (`None`, `bool`, a 64-bit `int`, a double, an object) and the payload. Objects (`Obj` with a
kind byte) are str (UTF-8 bytes; length and indexing in code points, ASCII strings at byte speed), list, tuple, dict and set
(one insertion-ordered hash table: an entry vector and an index), functions, natives, bound methods, generators, frames, code,
cells, types, instances (exceptions are instances with `args`, `__cause__`, `__context__` and a traceback), ranges, native
iterators, slices, dict views, host objects, tasks. Built-in types are `Type` objects with method dicts, so attribute lookup is
one path for every value (instance dict, then the class chain; functions bind, `staticmethod`/`classmethod`/`property` wrap).

The collector is a precise mark-and-sweep that runs only at the evaluator's **safe point**, the top of its loop, where every
live value is in a frame of a listed task, a global, a pinned value or a request field. Allocation never collects (it only
sets the flag), so a native builds results without rooting each piece; nested tasks (Python called from C) do not collect
either. Roots: the globals, builtins, modules and prelude dicts, the built-in types, interned strings, the tasks (each the
chain of its frames), pinned values (`State::pin`, `Ref`), what `HostClass::trace` marks, and the generators waiting to be
closed. `NFCAST_PY_GC_STRESS=1` (`State::gc_stress`) collects at every safe point.

### Heap size and the limit

The heap is also counted in bytes (`obj_size`: the object and its payload, an estimate), exact after a collection, plus the
objects made since (the safe point walks the young end of the heap list) and what older lists and dicts grew by. A collection
runs when the bytes double (or reach the limit) as well as when the object count does. With `State::heap_limit` set, a heap
still past the limit after a collection makes the next instruction raise `MemoryError`; an operation whose size comes from
the program (repetition, concatenation, `join`, padding and format widths, materializing a range) reserves first and raises
before allocating. One step may pass the limit by what it makes (a dict doubling its table). After a `MemoryError` the handler
gets some room (the traceback keeps the frames that hold the memory alive) until a collection finds the heap well under the
limit. A nested run (Python called from C) cannot collect, so its garbage counts until it returns.

### Closing dropped generators in CPython's order

A suspended generator whose pause point is inside a `try` (or `with`) is listed (`fin_gens`). A **drop event** is anything that
may have removed a generator's last reference: a store over a variable, attribute, list slot or dict key that held a generator
(or an exception whose traceback holds frames), `del`, a popped temporary or loop iterator, call arguments, a frame that ends
holding one, the end of an `except` block. A drop asks for a collection when control is back at the dropping frame's depth (a
call's arguments are dropped before the callee runs; `next(gen())` must close `gen()` after `next` returns, not during it).
That collection closes the listed generators nothing reaches, in list order, one at a time, as `R_FINALIZE` frames on top of the
current frame, so their `finally` blocks print where CPython's would: `for x in g(): break` closes `g` at the `break`. A dropped
generator that another dropped one reaches is left to its owner (`yield from` closes it, or the owner's frame drops it), so owners
close first, as reference counting orders them. Errors in a finalizer go to `State::err` as "Exception ignored in". The cost: one
full collection per drop event while such generators exist, and one when a generator is first listed. Differences: a generator
dropped only by clearing a whole container (or in a reference cycle) is closed at the next collection, not at once; cycles of
generators are not closed.

## Host API

All in `nfcast_py.hpp`:

- **Running**: `exec(src)` (statements, globals as the namespace), `eval(src)` (one expression), `call(fn, args)`, each
  returning a `Result`: `Done` with a value, `Suspended` with a `Task*`, or `Error` with the exception's class name, `str()` and
  traceback lines. `resume(task, v)`, `throw_into(task, type, msg)`, `abandon(task)`, `collect()`.
- **Namespaces**: `globals()` (the dict: the Ren'Py store), `get_global`/`set_global`/`del_global`, `register_module(name,
  dict or object)` for `import name`, `native(name, fn, data)` and `def_builtin(name, v)`.
- **Natives**: `NRes fn(State&, const CallArgs&, void* data)`; `CallArgs` has the positional and keyword arguments;
  `NRes::ret(v)`, `NRes::suspend()`, `S.error("ValueError", msg)`, `S.raise(exc)`.
- **Host objects**: subclass `HostClass` (`getattr`, `setattr`, `call` (may suspend), `trace`, `finalize`, `repr`) and make
  objects with `host_object(cls, data)`.
- **Values**: constructors (`Value::integer`/`number`/`boolean`/`none`, `str`, `list`, `tuple`, `dict`, `set`), `kind(v)`,
  `str_view`, `len`, `item`, `items` (dict entries in order, set elements), `instance_dict`, `type_name`, `repr`, `to_str`,
  `truthy`, `equal`, `dict_set`/`dict_get`/`dict_del` without running Python.
- **Roots**: a `Value` the host keeps across a run must be pinned: `Ref r(S, v)` (or `pin`/`unpin`). A `Result::value` is
  valid until the next run, resume or collection.
- **Sinks**: `out` (print), `err` (warnings); `max_depth`, `gc_stress`, `heap_limit`; `stats` (collections, frees, finalized
  generators, quickened instructions, deopts, heap bytes, memory errors).
- **Bytecode images**: `compile_to_bytes(src, filename)` and `exec_bytes(data, size)` (below); `check_bytes` checks without
  running.

## Bytecode images

An image is a header (`NFPY`, the format version, the opcode count, the payload size, an FNV-1a 64 checksum) and the module's
code object with its nested ones, little-endian and fixed width: 32- and 64-bit builds write the same bytes, and any State of
the same version runs it. Quickening state is not written. Loading bounds every count by the bytes left and checks every
operand index, jump target and exception-table entry, so a damaged image (a flipped bit, a cut, another version) is a
`ValueError` and nothing runs. Operand types and stack depths are not verified: a well-formed image is trusted like source
(as CPython trusts a `.pyc`), not a sandbox against crafted bytecode.

## Targets

Plain C++17 without exceptions or RTTI (`-fno-exceptions -fno-rtti` builds). Tested: the host (64-bit), `-m32`
(`NFCAST_PY_FLAGS=-m32 tests/nfcast-py/run.sh`), and wasm under node (`tests/nfcast-py/run_wasm.sh`, emscripten); compiled
for the PSP (`psp-g++`) and the Wio Terminal (`arm-none-eabi-g++ -mcpu=cortex-m4`) by `tests/nfcast-py/cross_check.sh`.
Python ints are 64-bit on every target.

## The subset (slice 1)

Statements: expressions, assignment (targets: names, attributes, subscripts, slices, tuples/lists with one `*`), augmented
assignment, annotated assignment, `if`/`elif`/`else`, `while`/`for` with `else`, `break`, `continue`, `pass`, `def` (defaults,
`*args`, keyword-only, `**kwargs`, decorators), `return`, `lambda`, `global`, `nonlocal`, `try`/`except`/`else`/`finally`, `raise
[from]`, `with` (several items), `yield`, `yield from`, `del`, `assert`, `import m [as n]`, `from m import a, b, *` (modules the
host registers), `class` (single inheritance, `super()`, class attributes, methods, `staticmethod`, `classmethod`, `property`
with a setter; instances' dunders: arithmetic and reflected, comparisons, `__len__`, `__getitem__`/`__setitem__`/`__delitem__`,
`__contains__`, `__iter__`/`__next__`, `__call__`, `__bool__`, `__str__`/`__repr__`/`__format__`, `__enter__`/`__exit__`,
`__getattr__`). Expressions: Python arithmetic (floor division and modulo signs, true division, `**`, shifts, bitwise; bool is
an int), chained comparisons, `and`/`or`/`not`, conditional expressions, `in`, `is`, calls with keywords and `*`/`**`,
subscripts and slices, attributes, list/tuple/dict/set displays with unpacking, comprehensions and generator expressions (own
scope), f-strings (conversions, nested format specs, `=`), the walrus. Built-ins: `print` (to `State::out`) `len range
enumerate zip map filter sorted reversed min max sum any all abs round divmod pow int float str bool list tuple dict set
frozenset isinstance issubclass repr iter next hasattr getattr setattr delattr callable hash id chr ord hex oct bin format vars
globals super type object`; str, list, dict, set and tuple methods (`format`, `%`, `join`, `split`, `strip`, `replace`,
`startswith`, `find`, `upper`/`lower`, `ljust`, `partition`...); the exception hierarchy from `BaseException` down
(`Exception`, `ValueError`, `TypeError`, `KeyError`, `IndexError`, `StopIteration`, `GeneratorExit`, `ZeroDivisionError`,
`NameError`, `UnboundLocalError`, `AttributeError`, `RuntimeError`, `RecursionError`, `AssertionError`, `ImportError`,
`OverflowError`...), with CPython 3.14's messages for the common errors.

Known differences from CPython: integers are 64-bit and overflow raises `OverflowError` (no bigints yet); sets iterate in
insertion order (CPython's order of small ints differs); case mapping and `isalpha`-style tests are ASCII only; no `bytes`
(`str.encode` returns the str); no multiple inheritance, metaclasses, `__slots__`, `__new__`, descriptors other than the
three wrappers, or `async`; `type()` takes one argument; relative imports and an import system are the host's.

## Specialization

Slice 1 does the first step of nfcast's plan in bytecode form, **quickening**: an instruction rewrites itself in place after
looking at its operands (the `aux` byte of `Instr`), guards what it assumed and gives way to the generic form when the guard
fails (`stats.quickened`, `stats.deopts`, as nfcast's `rewrites` and `deopts`). `BINARY_OP` becomes an integer or a float
add/sub/mul, `COMPARE_OP` an integer comparison. The next steps from `markshannon/faster-cpython`'s adaptive,
specializing interpreter are inline caches in the same `Instr` (not written to bytecode images): `LOAD_GLOBAL`
cached against the globals and builtins dict versions (every `dict_set`/`dict_del`/`dict_clear` bumps a dict's
`version`), `LOAD_ATTR` on instances cached against the instance's own type dict and instance-dict versions
(properties, exception specials and `__getattr__` fall through), and on kinds with no special case in `getattr`
(str, list, dict, scalars...) against the immediate type dict's version, `CALL` of a Python function (plain or bound
method) with exact arity and no defaults/`*args`/`**kwargs`/keyword-only skipping generic argument binding,
`CALL_KW` keyed on the `LOAD_CONST` names tuple (interned names resolve to slots by pointer; duplicates,
unknown or positional collisions fall through to the generic binder), `CALL_EX` keyed on the function
with keyword keys validated against the remaining slots, `FOR_ITER` inlined over a range, list or
tuple, `BINARY_SUBSCR` inlined over a list/tuple at an int index, and `UNPACK_SEQUENCE`/`UNPACK_EX` pushing
straight out of a list/tuple vector instead of copying it first.
Caches are not GC roots (a cached global must not keep a dropped generator alive), so a collection
clears them before marking. Feedback before speculation, as nfcast does (`ast.md`, "Feedback"),
is in for `BINARY_OP`/`COMPARE_OP`: an instruction records operand classes (int/float/other) until
`State::feedback_warm` (2) agreeing observations, then installs the integer or numeric form (int: add/sub/mul,
floordiv/mod, pow, shifts, bitwise; float: add/sub/mul/truediv and comparisons; str: concatenation); a numeric guard failure
re-profiles at most `State::reprofile_max` (2) times, and a non-numeric or disagreeing observation gives up
to the generic form (`stats.feedback_records`, `speculations_installed`, `feedback_generic`, `reprofiles`).
Then nfcast's tier: a hot code object whose instructions are all quickened is lowered to C++ like
nfcast's numeric kernels, with the frame as the entry and exit state, so a suspension point simply ends the compiled region.

## faster-cpython: done and left

Against `markshannon/faster-cpython`'s plan (four stages, ~1.5x each) and `tiers.md`.
The full write-out, with evidence per item, is `nfcast-py-faster-cpython.md`.
nfcast-py is not CPython:
it is a closed, suspendable subset for wasm/PSP/32-bit targets with no runtime code generation, no `ucontext`
and no C++ exceptions, so the JIT stages cannot be taken as written; the entries below say what that means here.

**Done (Stage 1, the adaptive, specializing interpreter)**

- Quickening with feedback for `BINARY_OP`/`COMPARE_OP` (above).
- Inline caches: `LOAD_GLOBAL`, `LOAD_ATTR`, `CALL`, `CALL_KW`, `FOR_ITER`, `BINARY_SUBSCR`, `UNPACK_*`.
- Small ints: a `Value` is a tagged immediate (64-bit int, double, object pointer), no int heap objects.
- Zero-overhead-style exceptions: a per-code-object exception table, searched at the faulting instruction.
- Calls and returns never recurse on the C stack: heap frames, a depth count (`max_depth`) instead of stack depth.

**Left, in plan order**

Stage 2 (runtime tweaks):

- [ ] Object layout and memory management: dicts keep a separate entries vector and probe-index vector, strings
      are `std::string`, there are no small-dict/small-list inline forms, and the collector is mark-and-sweep
      only, run at safe points — with generational minor collections that sweep
      the young prefix since the last major (no incremental marking).
- [ ] Faster calls and returns beyond the fast paths above: native/host calls, generator resume and
      `__init__` still go through the generic binder; no call inlining.
- [x] String concatenation, sequence repetition (`Q_REPEAT`) and `STORE_ATTR` for plain instances
      (dict-version guarded). Still generic: string `%`, mixed types, `STORE_GLOBAL`, dict/string subscripts.
- [x] Feedback for all quickened forms except `LOAD_GLOBAL` (whose version guard already invalidates).
- [ ] Bigints (see Next, item 2): overflow still raises `OverflowError` instead of widening.

Stage 3/4 (JIT, tiers 2/3):

- [ ] Runtime code generation is out for the targets (no executable memory on wasm/PSP, no threads). The
      nfcast-py route is a precompiled tier instead: a hot code object whose instructions are all quickened,
      lowered to C++ at build time with the frame as the entry/exit state, so a suspension point ends the
      compiled region (see Next, item 4, building with nfcxx). Not started.
- [ ] Tier 0/1 split: there is one tier today; module/class bodies run in the same loop as functions.

Guidelines from the plan:

- [ ] Tier -1: no `sys.settrace`-style profiling/debugging API (deliberately, as in the plan); only the
      `stats` counters. A low-overhead profiling hook, if one is wanted, belongs in quickening.
- [x] Predictable performance: benchmark suite in `tests/nfcast-py/bench.sh` (not in `run.sh`), so a
      change to a cache or handler can be measured on one machine.
- [ ] Maintainability: the quickening state and caches live in `Instr`, with the guards in the VM loop; keep
      new specializations in that shape, and give each a case that breaks its assumption (as `quickening.py`
      and `feedback.py` do).

## Tests

`tests/nfcast-py/run.sh` builds the engine with the host C++ compiler and runs:

- `cases/*.py`: programs whose stdout must equal the committed `.out` that CPython 3.14 wrote (`regen.sh`): arithmetic,
  strings and formatting, control flow, functions and arguments, closures, comprehensions, collections, generators
  (send/throw/close, `yield from` delegation, PEP 479), exceptions (chaining, `finally` order, re-raise), classes and dunders,
  `with`, and the finalization order of dropped generators (`finalize.py`, `finalize2.py`). Each runs plain and with a
  collection at every safe point.
- `host.cpp`: a `pause(x)` native that suspends, inside a loop, a nested function, a generator (also resumed with `send`), a
  `try`/`finally` and a sort key; `throw_into` caught by the script; `abandon` running `finally` blocks in a function and in a
  generator, `with` exits that cannot suppress it, a generator held only by the abandoned task closed; suspension refused in
  a nested call; a host `Character` object (attributes, called as a function that suspends); walking the globals after a run;
  pinned values across collections; quickening counters; the heap limit (growing lists, dicts and strings, one-shot
  requests, a caught `MemoryError`, garbage under the limit); bytecode images (run and suspended in another State, every
  flipped bit and cut refused, forged ones checked without crashing). Plain and under GC stress.
- Each case also runs from a bytecode image compiled by another State. CI also runs the `-m32` and wasm builds and the
  Cortex-M4 compile (`.github/ci-test-matrix.yml`, the nfcast leg).

## Next

1. **Classes**: multiple inheritance (C3 MRO), `__new__`, `__slots__`, the descriptor protocol, `__init_subclass__`; dunders
   called from built-ins run as frames (tail calls) instead of nested tasks, so `print(obj)` with a waiting `__str__` suspends.
2. **Bigints**: an arbitrary-precision int behind the `int` tag's overflow paths (the overflow checks are where they go).
3. **Specialization** as above, then the tier.
4. **Building with nfcxx** (`NFCXX_BACKEND`, as `tests/ast/run.sh` does); running on the PSP and the Wio, not only compiling.
5. **The mruby-renpy binding**: an mrbgem that owns a `State` per game; the store becomes the globals dict (or a host object
   over the Ruby store while both interpreters coexist); `renpy.pause`, `renpy.input`, `renpy.call`, `renpy.say` and `Character`
   become natives and host classes that return `NRes::suspend()` where `python_hook` returns a waiting lambda today, and a
   `PyTask` becomes a `Task*` resumed from the game loop; `PyTask#abandon` is `State::abandon`; `PyHeap.collect` is
   `State::collect` (the finalization order above is what `close_unreached` emulates). Saves walk the store with
   `items`/`kind`; rollback snapshots are host-side copies. On the 32-bit-`mrb_int` targets a Python int beyond 31 bits must
   cross into mruby as a bigint or a float, never through a C `mrb_int` (rpg-maker-clone's AGENTS.md, "`mrb_int` is 32-bit").
