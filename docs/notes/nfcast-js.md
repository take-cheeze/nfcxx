# nfcast-js: an embeddable JavaScript subset on heap frames

`lib/ast/js` is an interpreter for a subset of JavaScript written in plain C++17, a frontend of the nfcast family beside
`nfcast-rb.md` (Ruby) and `nfcast-py.md` (Python). It is made for one consumer first: rpg-maker-clone's RPG Maker MV / MZ
engine (`mruby-mvjs`), which ran on QuickJS before. What that consumer needs shapes it:

- The same targets as the rest of rpg-maker-clone: the browser (wasm), the PSP and other 32-bit targets with small C stacks.
  So no C++ exceptions, RTTI, threads or `setjmp`, and JavaScript calls must not recurse on the C stack.
- A host that owns the globals: natives set on plain objects, values passed both ways, JavaScript called every frame.
- The dialect of `rpg_*.js` and its plugins: ES5 constructor functions and prototype chains, with ES2015+ in MZ (classes,
  arrow functions, `let` / `const`, template literals, destructuring, spread).

```cpp
nfcast::js::State S;
S.set_global("add", S.native("add", [](nfcast::js::State& S, const nfcast::js::CallArgs& a, void*) {
  double x, y;
  if (!S.to_number(a[0], &x) || !S.to_number(a[1], &y)) return nfcast::js::NRes::err();   // the conversion threw
  return nfcast::js::NRes::ret(nfcast::js::Value::number(x + y));
}));
nfcast::js::Result r = S.exec("[1, 2, 3].map(x => add(x, 10)).join()", "main.js");       // r.value: "11,12,13"
```

It has replaced QuickJS in rpg-maker-clone; "What is missing" below lists the gaps. On test262 (revision
`2d7b22ad5277`, each file in sloppy and strict mode) it passes 52,269 of 54,110 files (96.6%, with naraku's tables built in), where the quickjs-ng that
rpg-maker-clone used passed 45,013 (83.2%); `tests/nfcast-js/test262.py` measures it.

## Layout

| File | Contents |
| --- | --- |
| `nfcast_js.hpp` | the public API: `Value`, `State`, `Result`, `CallArgs`, `NRes`, `HostClass`, `Ref` |
| `nfcast_js_impl.hpp` | internals: the heap objects, code, frames, the opcodes, `StateImpl` |
| `nfcast_js_ast.hpp`, `nfcast_js_parse.cpp` | the lexer (automatic semicolons, templates, the regex / division choice) and the recursive-descent parser to a tree |
| `nfcast_js_compile.cpp` | scopes and closures, the compiler to bytecode, the stack-depth check |
| `nfcast_js_vm.cpp` | the evaluator: calls, returns and exceptions between heap frames; operators; `State`'s entry points |
| `nfcast_js_obj.cpp` | the collector, strings, properties, conversions, number formatting, iteration, the value API |
| `nfcast_js_lib.cpp` | Object, Function, Array, the errors, Map, Set, the globals, the prelude (built-ins written in JavaScript) |
| `nfcast_js_text.cpp` | String, Number, Boolean, Symbol, Math, JSON |
| `nfcast_js_more.cpp` | Reflect, the symbol registry and the well-known symbols, the URI functions |
| `nfcast_js_regex.cpp` | the regular expression compiler and matcher, RegExp objects |
| `nfcast_js_typed.cpp` | ArrayBuffer, the typed arrays, DataView |
| `nfcast_js_date.cpp` | Date |
| `nfcast_js_temporal.cpp` | Temporal, in JavaScript, compiled when a program first mentions it |
| `nfcast_js_calendar.cpp` | Temporal's calendars other than `iso8601`, in JavaScript, compiled when a program names one |
| `nfcast_js_tz.cpp` | time zones, from the system's TZif files |
| `nfcast_js_proxy.cpp` | Proxy: where the object model hands an operation to a handler's trap |
| `nfcast_js_unicode.cpp`, `nfcast_js_unicode_names.inc` | the code points of `\p{...}`: naraku's tables, under the names ECMA-262 allows |
| `nfcast_js_module.cpp` | modules: loading through the host, linking imports to the exporters' cells, namespace objects |
| `nfcast_js_bigint.cpp` | BigInt: the arithmetic on 32-bit limbs, the conversions, the `BigInt` function |
| `nfcast_js_aot.hpp`, `nfcast_js_aot.cpp` | lowered functions: the registry and the hash, what their code calls (the emitter is `tools/nfcast-js-aot`) |

Tests: `tests/nfcast-js/run.sh` (below). `NFCAST_JS_DIS=1` prints the bytecode of every compiled function on stderr.

## Execution model

As in nfcast-py, the source is parsed to a tree (the compiler's input only) and compiled to a stack bytecode that one loop
runs over **heap frames**. A JavaScript call pushes a frame and the loop goes on in it; depth is a count (`State::max_depth`,
`RangeError: Maximum call stack size exceeded`), and the value stack is one fixed block (`State::stack_slots`).

What the caller does with a frame's result is the frame's **RetKind**, so the things that call JavaScript from the middle of
an instruction do not nest a run either:

| RetKind | Caller | On return |
| --- | --- | --- |
| `R_NORMAL` | a call, `new`, a getter reached by a property read | push the value (`new`: the object unless the function returned one) |
| `R_SUPER` | `super(...)` | bind the result as the derived constructor's `this`, push it |
| `R_DISCARD` | a setter reached by an assignment | nothing: the assigned value is already the expression's |
| `R_FOROF` | `for-of` calling a user iterator's `next()` | push `value`, or leave the loop when `done` |

`f.call(t, ...)` and `f.apply(t, args)` are rewritten in place into the call of `f` (`do_call`): MV's
`Base.prototype.initialize.call(this)` chains cost a frame each, not a C recursion. Built-ins that take callbacks (`forEach`,
`map`, `filter`, `reduce`, `sort`, `Array.from`, `Map.prototype.forEach`...) are written in JavaScript, the **prelude**
(`kPrelude` in `nfcast_js_lib.cpp`), for the same reason.

What does nest a run on the C stack is JavaScript called **from C**: a host native calling `State::call`, and `toString` /
`valueOf` / a getter reached from inside a helper (`a + obj`, `String(obj)`, `JSON.stringify`'s `toJSON`, a string
`replace` with a function).

**The C stack has a budget**, `State::max_c_stack` (192 KiB by default, which fits a 256 KiB stack), measured from where
the host entered the State. Three things recurse on it and each checks it: the parser (which also counts nested
constructs), the compiler's walk of statements and expressions, and a nested run or a native called from a native (a
nested array's `join`). Past the budget the program gets a `SyntaxError` ("Too much nesting") or a `RangeError`, where
it used to end the process: a `valueOf` that recursed 1000 deep, or a sum of 600 terms, overflowed a 256 KiB stack.
Operator chains do not recurse at all: `a + b + c + ...` and `a && b && ...` lean to the left as deep as they are
long, and the compiler walks that spine in a loop, so a concatenation of 100,000 strings compiles. What stays bounded
by the budget is real nesting (about 240 parentheses, 380 blocks, 430 chained conditionals, 190 `else if`s with the
default) and chains that lean right or go through calls and members. `tests/nfcast-js/deep.py` runs such programs on a
256 KiB stack.

**Exceptions** use a handler stack: `TRY_PUSH` records the frame, the handler and the stack depth; a throw cuts back to the
newest handler of the running `run()`. No C++ exception is involved: a helper that throws sets the pending exception and
returns false. A `finally` block is compiled inline at each exit of its `try` (fall-through, the handler that re-throws, and
every `return` / `break` / `continue` that leaves it).

**Variables.** Each variable has its own local slot. A variable a closure captures lives in a cell; which ones are captured
is only known when the function is compiled, so accesses are emitted as local ones and rewritten at the end
(`Compiler::finish`). `let` / `const` start uninitialized (the temporal dead zone); a `for (let ...)` loop gets a fresh cell
per iteration. After compiling, `Compiler::measure` walks the bytecode and computes the stack depth at every instruction:
the deepest is what a call reserves, and two ways to an instruction that disagree are reported as a compiler bug.

### Generators and async functions

A generator is its frame while the frame is not running: at a `yield` the frame's slice of the value stack and its handlers
are saved in the generator object and the frame is popped; `next` / `throw` / `return` put them back at whatever stack
position the caller is at (`do_call` turns the three methods into the resumption in place, so a generator call does not
nest a run either). `return()` raises a marker that only the frame's `finally` handlers see. `yield*` forwards `next`,
`throw` and `return` to the delegate.

An async function is the same coroutine driven by promise reactions: called, it runs up to its first `await`; each settled
promise resumes it (`async_step`), and its completion settles the promise the caller got. An async generator queues its
`next` / `throw` / `return` requests and serves one at a time. Promise itself is written in JavaScript in the prelude over
a native job queue, which `State::exec` and `State::call` drain before they return (`State::run_jobs`).

A `for-of` loop left early (break, return, an outer continue, an exception) closes its iterator; array destructuring steps
the iterator only as far as the pattern goes, then closes it.

### Classes

A class has a scope of its own with its name and one variable per private name: the name's symbol, made anew each time the
class is evaluated. `#x` is thus an ordinary closure variable (an undeclared one is a compile error) and a private member
is an own property keyed by that symbol, never listed. Instance fields and private methods are installed by a function the
compiler makes up, run at the start of a base constructor and after `super()` in a derived one.

### Direct eval and with

A call written `eval(...)` records the variables in scope at that point (`FuncProto::EvalSite`), which all become cells.
When the callee turns out to be the intrinsic `eval`, the string is compiled as a function nested in a made-up one whose
locals are those variables, so each use is an upvalue bound to the caller's cell, and the function runs as a frame with
the caller's `this`. Any other callee is an ordinary call (an indirect eval runs against the globals).

A `with` statement keeps its object in a hidden variable; inside it, a name that is not declared nearer is compiled to a
test of the object (and of its `Symbol.unscopables`) before the ordinary access.

### Modules

A module compiles to two functions over one set of **cells**, one per module-level variable: `init` makes the
top-level function declarations when the module is linked (so a cycle can call them before either body ran), `body` is
the rest, an async function when it awaits at the top level. An import is not a copy: the linker puts the exporting
module's own cell in the importer's function, which is what makes the binding live. The order of evaluation, with
top-level `await`, is the specification's algorithm written in the prelude (`modEvaluate`); a namespace object is a
Proxy over the cells. The host gives the sources through `State::module_loader`, and modules stay loaded for the
State's life.

### Regular expressions

A pattern is compiled to a small program for a backtracking matcher with an explicit backtrack stack (only a lookaround
nests a run), so a long match does not use the C stack. A lookbehind is compiled right to left. `RegExp.prototype.exec` and
`test` and the flag getters are native; `flags`, `toString` and the `Symbol.match` / `matchAll` / `replace` / `search` /
`split` methods are the specification's algorithms in the prelude (with a native way for the usual case, `PRISTINE`
below), and the String methods dispatch to them.

`\p{...}` takes its code points from **naraku** (`3rd/naraku`, Unicode 18): `-DNFCAST_JS_NARAKU -I 3rd/naraku` compiles
naraku's generated tables into `nfcast_js_unicode.cpp` (with them come the strings of `\p{RGI_Emoji}` and the like, the case
mapping and folding of every script and the normalization forms), and without the define a property escape is a
`SyntaxError` saying so (rpg-maker-clone checks nfcxx out without naraku). Only the tables are used, not naraku's
matcher, whose syntax is Ruby's. A class's ranges are sorted and merged when the expression is compiled, so membership
is a binary search.

## Values and the heap

A `Value` is 16 bytes: a tag (undefined, null, boolean, a double, a string, a symbol, an object) and the payload. All numbers
are doubles. Strings are UTF-16 (`length`, `charCodeAt` and indexing are exact); the host API converts to and from UTF-8.
Property keys are interned strings (atoms) or symbols, compared by pointer; an object keeps its properties in creation order
with an index once there are more than eight. Arrays keep dense elements (a hole is a marker value). The concatenation
of two strings of 128 units or more is kept as its two halves and joined when its text is first read (`ROPE`), so that
appending in a loop does not copy the string each time.

The collector is a precise mark-and-sweep that runs only at the evaluator's **safe points** in the outermost `run()`
(a jump, and where a frame is entered or left: every loop and every call passes one), where every live value is on the
value stack, in a frame, a global, a pinned value or what a `HostClass::trace` marks. Objects made and the bytes of
strings made since the last collection make one due. Allocation never collects, so a native builds its result without rooting each piece, and a nested
run (JavaScript called from C) does not collect. A host that keeps a value across a call that runs JavaScript pins it
(`State::pin`, `Ref`). `NFCAST_JS_GC_STRESS=1` (`State::gc_stress`) collects at every safe point.

## Speed

A plain switch-dispatched interpreter, with these shortcuts (each named in the source by the tag given), each with the
general path behind it (`tests/nfcast-js/cases/fast_paths.js` runs the programs that break what each one assumes):

- `PEEPHOLE`: the compiler merges a comparison with the jump after it, a store with the pop after it, and `i++` / `i--`
  whose value is not used into one instruction each. Arithmetic, bitwise operators and comparisons on two numbers do not
  leave the loop; an instruction is read in place, not copied.
- `Compiler::fuse`, once a function is complete: the first instruction of the commonest remaining pairs (two `GET_LOCAL`s,
  `GET_LOCAL` or `PUSH_THIS` then `GET_PROP`, `PUSH_INT` then an operator) becomes one that does the work of both when the
  operands allow it and skips the second. The second stays where it was, for a jump that lands on it and for the cases the
  fused one leaves to it, so no offset, line or stack depth changes.
- `DIRECT_CALL`: in the built-ins written in JavaScript, `f.call(t, ...)` compiles to the call of `f` itself. A for-of
  over a generator takes each yielded value without a result object.
- `FAST_GET`: a named property's instruction remembers in `b` where its object had the property the last time, and
  otherwise walks ordinary objects' own data properties; a store to an existing own property is made in place.
  `GLOBAL_CACHE`: the same for a global. The position is used only when the key there is still the name and the property a
  data property (writable, for a store): a deleted, moved or redefined property is simply not found there. A store to an
  array's hole or just past its end is made in place while no prototype has an indexed property (`PLAIN_PROTOS`).
- `SHAPE`: objects and arrays carry a number for the list of their keys; adding a key leads to the same next number for all
  of them. It is 0 (nothing known) for functions, after a key is deleted, and past 128 properties. The numbers never
  describe attributes or values, which are read from the property each time. A literal's property whose step is known is
  added without a look for a key of that name.
- `LOOK_CACHE`: where a name is for a receiver's shape and prototype: in the receiver, in an object of its prototype chain,
  or nowhere. Its entries, like those of the shapes' table, have four places each, and the table is doubled (512 to 8,192)
  when a program uses more than fits: which entries fall together depends on where objects are in memory, and with one
  place each a program took up to twice as long in some runs. A receiver without a shape has its own keys looked at first.
  Every object an entry looked through is marked (`in_chain`); adding or removing a key of a marked object, setting its prototype (`set_proto_of`: use it
  for any object that is not new) and a collection empty the cache. A store that finds the name nowhere, or as a writable
  data property of a prototype, adds the property without asking the chain again. Objects of more than 8 properties are
  searched by `PropIndex`, an open-addressed table. An instruction remembers which entry it used last (`look(Ins*, ...)`), and a
  getter or setter up the chain is found the same way (`look_above`).
- `JSON`: runs of plain characters are copied at once, keys are looked up in the text itself, integers of up to 15 digits are
  read and written without a string, and an object like the last one is filled by its shape (`add_known`).
- `elem_to` / `elem_from`: `a[i]` and `a[i] = v` for an element that is there, of an array or a typed array of numbers.
  `length` of a typed array is answered without a call while the getter found for it is the built-in one (`is_ta_length`). In
  the prelude `a.initElem(k, v)` defines an element, so that `map` asks no setter up the chain.
- `THREADED`: with GCC and Clang the hot instructions jump straight to the next one's code. `PLAIN_CALL`: a call of a
  function with nothing to set up but its frame is made in the loop.
- `EVAL_CACHE`: each place a direct `eval` is written keeps the code of the last sources it ran, compiled; a damage
  formula evaluated again is only run.
- `SCRIPT_CACHE`: `State::exec`, an indirect `eval` and `Function` keep the code of the last 64 short sources, by realm and
  file name; a probe the host runs every frame is compiled once.
- `REGEX_CACHE`: one compiled program per pattern and flags, so a literal in a loop is compiled once; `FIRST_SET`: a
  search skips the positions where the pattern cannot start; `PRISTINE`: for a RegExp object nobody has changed,
  `match`, `replace`, `split`, `search` and `test` run in one native call each. `SPAN`: a loop over one character
  (`\d+`, `[^>]*`, `.*?`) is one instruction that scans ahead and gives characters back by position, not at all when what
  follows can never match one of them.
  `NEEDLE`: text that every match contains (found on the compiled program: the instructions no jump goes around) is searched
  for first, eight units at a time with SSE2 or NEON. A search ends where there is none left, and otherwise starts no further
  back from it than what the program can consume before it. `HEADS`: without a needle of three units or more, the first
  three units a match can begin with, in eight sets of alternatives, so that `foo|bar|baz` is tried only where one of them
  may be; made at the first search of 256 units or more. Both only skip positions; the matcher still decides. They are the
  string extraction and the bucketed string matcher of "Hyperscan: A Fast Multi-pattern Regex Matcher for Modern CPUs"
  (NSDI 2019), cut down to one pattern at a time.

- `CELLS`: a freed block of up to 512 bytes (256 on a 32-bit target) goes on a list for its size and is given out again:
  objects, blocks of properties, array elements, upvalues. A collection first returns to the C library what the lists still
  hold, which is what the program did not need since the last one. The lists belong to the thread, not to the State; build
  with an empty `NFCAST_JS_THREAD_LOCAL` for a target that has no `thread_local`. Under AddressSanitizer every block is
  allocated by itself. A string's text lies in the string's own block (`Str::inl`), except one too long for a list that came as
  a `std::u16string`, which is kept as it is. A plain object's first properties are in the object's own block, with room for what its literal has
  (the operand of `OP_NEW_OBJECT`) or for what the last object of the same constructor ended with.
- `LOCAL_SP`: the hot instructions keep the stack pointer and the program counter in registers; the instruction being run is
  found from the latter (`HOT`), so that not both have to be kept. `Compiler::fuse` also makes one instruction of `a[i]` on
  two locals, `a[1]`, `v++` whose value is used (`POST_INC`), a loop's `i++` with the jump back, `this.m`, the prelude's
  `i in a` tests and an assignment to a property whose value is not used.
- `SORT_PLAIN`: `sort` with no comparator over strings and numbers, or with `(a, b) => a - b` over numbers, is one
  native stable sort: no program can tell.
- The lexer's tokens refer to the source, and syntax nodes are allocated in chunks: a 435 KB script loads in 20 ms.

On 18 micro-benchmarks (calls, loops, properties, arrays, strings, JSON, regular expressions, typed arrays, `eval`) it
takes about 0.63 of the time of the quickjs-ng that rpg-maker-clone pins, as a geometric mean: a tenth on repeated
`eval`, a sixth on Map and Set, 0.5 to 0.8 on calls, methods, properties, allocation, typed arrays, JSON and regular
expressions, level on loops, float math, array methods and strings, 1.1 on closures and generators.
Start-up (compiling the built-ins written in JavaScript) costs about 15 ms.
Not there: a collection inside a nested run.

`tests/nfcast-js/bench/run.sh` times three programs, each in one style of JavaScript, against Node.js and any other
engine named (`NFCAST_JS_BENCH_ENGINES="quickjs-ng=/path/to/qjs"`); every engine must print the same lines. The styles
are those of "The overhead of running JavaScript in WebAssembly" (00f.net, 2026-12-23), which measures an interpreter
compiled to WebAssembly, the kind of engine this is, at 40 to 67 times Node's time on integer code:

| Program | Style | nfcast-js | quickjs-ng | Node 22 |
| --- | --- | --- | --- | --- |
| `int_kernel.js` | ChaCha20 and SHA-256 over one typed array, as C compiled to JavaScript writes them | 2.8 s | 2.0 s | 0.08 s |
| `class_tables.js` | classes, typed arrays, small loops of table lookups (matrices over GF(256)) | 0.6 s | 0.7 s | 0.06 s |
| `objects.js` | MV-style sprites and battlers, a parser built from closures, strings | 2.3 s | 2.0 s | 0.20 s |

Native x86-64, `-O2`, the whole process, on a shared machine where the same binary varies by 15 to 20%.

### Ahead of time

An interpreter in WebAssembly cannot be made fast enough and a compiler can: that is the article's point. A browser build
and a PSP build have no JIT to fall back on, so `tools/nfcast-js-aot` lowers functions to C++ when the player is built:

```
nfcast-js-aot [--prelude] [--name IDENT] [--all] [--stats] rpg_core.js rpg_objects.js ... > lowered.cpp
```

The player compiles `lowered.cpp` with the engine and calls `nfcast::js::aot_register(IDENT)` (`nfcast_js_aot.hpp`) before
it makes its first State. `--prelude` lowers the built-ins written in JavaScript too.

- **What is closed.** A game ships its own `rpg_*.js` and plugins, so the player does not know the program. But the core
  scripts of one MV / MZ version are the same files in nearly every game, and a plugin changes them by replacing
  functions on prototypes, not by editing them. So the unit is the function, not the program: `Compiler::finish` hashes a
  function's bytecode, constants and frame layout (128 bits, before `fuse`), and a function that is in a registered table
  runs lowered. Any other (an edited core script, a plugin, a damage formula's `eval`) is interpreted. Nothing is assumed
  about the rest of the program, so there is no assumption for a dynamic feature to break.
- **The shape of the lowered code.** One C++ function per `FuncProto` runs a frame until control leaves it: a call of a
  JavaScript function (`A_RELOAD`), a return, a throw, or an instruction for the evaluator (`A_INTERP`). The frame, the
  value stack and the handlers are the evaluator's. `OP_AOT` is
  written over the instructions the code can be entered at: the start, loop heads, after a call and after what is left to
  the evaluator. A function without lowered code pays nothing.
- **Calls.** A lowered function that calls a lowered function runs it as a C++ call (`aot_call`), after writing what it still
  needs to the frame. The callee's frame is a frame like any other, so whatever ends the nest early (an instruction for the
  evaluator, a throw, a call of something not lowered) only returns up through the C++ calls, and the evaluator goes on
  from the top frame. The C stack stays bounded: at most 64 calls nest and not past a quarter of `max_c_stack`; then the
  evaluator makes the call. Once there is a second realm it makes every call that enters a function, for it enters the
  function's realm; lowered code then only calls the natives of its own. Since a callee without lowered code ends the nest, small functions are lowered too; left out are
  scripts without a loop and functions that are mostly left to the evaluator (`--all` takes them).
- **Bails.** An instruction there is no code for, and an operand that is not what the fast code wants, leaves the frame as
  the evaluator would have it at that instruction and nothing done; the evaluator runs it and comes back at the next entry.
  No slow path called from lowered code runs JavaScript (an accessor, a proxy's trap, an object's `valueOf` are bails), so
  what C++ variables hold needs no rooting.
- **Types.** A forward pass finds, for each local and stack slot at each instruction, an integer with its range (never
  -0), a number, a boolean or any value; those live in C++ variables of that type and are written to the frame only
  before a call, a collection or a bail. A counter (`i++`, `i += 4`) is taken to stay in int32 and checked; an element read
  only by a bit operator is read as an int32. What an entry finds in the frame is checked against the pass's types, and
  the evaluator goes on when it differs, which is what makes the guesses safe.
- **Left to the evaluator**: generators and async functions, functions with a direct `eval` (whole); `for-in`,
  `in`, `instanceof`, `super`, private names, spread, class definitions, `throw` (the instruction).

User time of the bench programs, the least (and the median) of 9 to 15 runs on a shared machine, x86-64, `-O2`
(`int_kernel.js`: 3). The times are noisy, up to a fifth either way, and more for `methods`, whose time depends on where its
objects are in memory. `methods` is a program written for this table, 172 methods over four classes of constructor
functions that inherit from each other, as RPG Maker's do:

| Program | Evaluator | Lowered | |
| --- | --- | --- | --- |
| `int_kernel.js` | 2.86 s (2.88) | 0.19 s (0.20) | 15 times faster |
| `class_tables.js` | 0.65 s (0.76) | 0.23 s (0.29) | 2.8 times |
| `objects.js` | 1.90 s (2.17) | 1.54 s (1.65) | 1.2 times |
| `methods` | 0.50 s (0.58) | 0.31 s (0.36) | 1.6 times |

The same in WebAssembly (Emscripten 6.0.13, `-O2`, run by Node.js 22; 5 runs, `int_kernel.js`: 3; with the start):

| Program | Evaluator | Lowered | |
| --- | --- | --- | --- |
| an empty program | 0.29 s (0.31) | 0.51 s (0.56) | the lowered code is compiled when it is loaded |
| `int_kernel.js` | 10.9 s (11.2) | 1.56 s (1.65) | 7 times faster |
| `class_tables.js` | 2.16 s (2.42) | 1.26 s (1.49) | 1.7 times |
| `objects.js` | 4.29 s (6.06) | 3.47 s (4.08) | 1.2 times |
| `methods` | 1.51 s (1.58) | 1.75 s (1.81) | slower: the start costs more than the program gains |

Lowering is for code that computes first, then for calls of small methods. What `objects.js` does most, allocating objects
and freeing them, is the engine's work and the same for both. No PSP build has been measured. The code is large: 1.9 MB of
text for the 380 built-ins lowered (x86-64), and lowering everything takes a WebAssembly module from 1.0 to 4.7 MB. A build
should lower the files that need it, not everything.

A program must be lowered from the very text that runs: a line put in front changes its top-level code, which then is
interpreted (its functions are still found).

`NFCAST_JS_AOT=1 tests/nfcast-js/run.sh` lowers every test program, the built-ins and the modules and requires the same
output, also with a collection at every safe point and with three entries in four passed by at random
(`NFCAST_JS_AOT_STRESS`). `tests/nfcast-js/aot` has a program that breaks each thing taken for granted, the same program
with one function edited (one function fewer must match), and `fuzz.py`, which writes random functions whose results must be
the evaluator's: the article's JZ gave `Math.ceil(5 / 2)` as 2 at `-O3`, and only comparing shows that.

## What is supported

- **Syntax**: `var` / `let` / `const`, functions (declarations, expressions, arrows, defaults, rest, `arguments`), closures,
  generators and `yield*`, `async` / `await`, async generators and `for await`, classes (`extends`, `super`, static members,
  accessors, computed names, fields, private names and methods, static blocks; subclasses of Error, Array, Map, Set and of
  host natives), object and array literals (shorthand, computed keys, methods, accessors, spread, `__proto__`), template
  literals and tagged templates, regular expression literals, destructuring (declarations, parameters, assignments,
  defaults, rest), spread calls, every operator including `**`, `??`, `?.` and the logical assignments, `new.target`,
  modules (`import` / `export` with live bindings and cycles, top-level `await`, `import()`, `import.meta`),
  `for` / `for-in` / `for-of` / `while` / `do`, labels, `switch`, `try` / `catch` / `finally`, `with`, direct `eval`, `using` and
  `await using` declarations, automatic semicolon insertion,
  sloppy and strict code (a write that cannot be made throws in strict code).
- **Built-ins**: Object, Function (call, apply, bind, the `Function` constructor), Array, String, Number, Boolean, Symbol
  (the registry and the well-known symbols `iterator`, `asyncIterator`, `hasInstance`, `toPrimitive`, `toStringTag`,
  `species`, `dispose`, `asyncDispose`), Math, JSON, Map, Set (with the set-algebra methods), Promise, RegExp, Date,
  ArrayBuffer (resizable too), SharedArrayBuffer and Atomics (one thread: `wait` never blocks, `waitAsync`'s
  time limit is looked at when the host runs promise jobs), the typed arrays (BigInt64Array and BigUint64Array too; `Uint8Array` to and from base64 and hex), DataView, Reflect, BigInt (a result past about two million bits is a RangeError),
  DisposableStack / AsyncDisposableStack / SuppressedError, Proxy (every trap, with its invariants),
  Iterator and the iterator helpers, WeakMap / WeakSet / WeakRef / FinalizationRegistry (see below), the iteration protocol, Error and its subtypes (`cause`, `stack`, AggregateError), the URI functions, `parseInt`,
  `parseFloat`, `isNaN`, `isFinite`, `globalThis`, `console`, `queueMicrotask`.

## What is missing

Each of these is a `SyntaxError` naming it, or an absent global, not a silent difference:

- In modules: there is no `import source` declaration; `import.source(x)` rejects (a JavaScript module has no source object).
- Intl. Temporal has every calendar, but its `toLocaleString` is `toString`.
- Without naraku's tables (below): Unicode property escapes (`\p{...}`), the properties of strings of the `v` flag and
  `String.prototype.normalize`. `Bidi_Mirrored` and `Changes_When_NFKC_Casefolded` are never there.
- Some early errors: the common ones are checked (redeclarations, strict-mode names and literals, parameter lists,
  class member rules, labels, misplaced `super` / `new.target` / `yield` / `await`), the rarer ones are not, so some
  code the specification rejects at parse time is accepted.

And these differ from the specification on purpose or for now:

- An array holds at most 2^26 elements (an index
  or length past that is a RangeError; there are no sparse arrays) and a string 2^28 units.
- Without naraku's tables `toUpperCase` / `toLowerCase` and case-insensitive matching cover ASCII, Latin-1, Latin
  Extended-A, basic Greek and Cyrillic and the fullwidth forms only. `localeCompare` compares code units.
- `JSON.stringify` with a replacer writes integer-like keys first, whatever order the replacer array gives.
- `Math.random` is a fixed-seed xorshift: the host seeds `StateImpl::rng` when it wants another sequence.
- `console.log` renders objects in its own compact form, not Node's.
- The weak collections hold their keys strongly (the collector has no weak references): a WeakMap entry lives as long
  as the map, a WeakRef never clears, a FinalizationRegistry never calls back. The matchAll iterators are kept alive by a
  map for the same reason.
- Temporal appears when source text containing the word is compiled: a name put together at run time
  (`globalThis['Temp' + 'oral']`) finds it only if some source spelled it out before.
- Time zones come from the system's database (`$TZDIR`, else `/usr/share/zoneinfo`). Where there is none Temporal knows UTC
  and the offsets only, and Date asks the C library for the local time. The local zone is looked up once a thread.
- The Chinese and Korean calendars follow the new moons and solar terms as computed (with an ephemeris) for 1900 to 2100 and
  1900 to 2050; other years come from their mean motion, and are only near what was in use. ICU is a day or a month off in some
  of those years.
- The `toLocaleString` family of Date writes what `en-US` does, whatever locale is asked for; Temporal's is `toString`.

For test262 what remains is a long tail (agents, corners of the language); the 3% of the suite that needs Intl is out of scope (QuickJS does not pass it either).

## The host API, next to the QuickJS calls mruby-mvjs makes

`mruby-mvjs` still makes these calls: its `src/nfcast/quickjs.h` maps them to nfcast-js.

| QuickJS in `mruby-mvjs/src` | nfcast-js |
| --- | --- |
| `JS_NewRuntime` / `JS_NewContext` / `JS_FreeRuntime` | `State` |
| `JS_Eval(..., JS_EVAL_TYPE_GLOBAL)` | `State::exec` (the value is the last expression statement's) |
| `JS_Call` | `State::call`, `State::construct` |
| `JS_NewCFunction` | `State::native` (`CallArgs`: `this_val`, `argv`, `argc`, `new_target`) |
| `JS_GetGlobalObject`, `JS_GetPropertyStr` / `Uint32`, `JS_SetPropertyStr` / `Uint32` | `global`, `get` / `get_index`, `set` / `set_index`, `get_global` / `set_global` |
| `JS_NewObject`, `JS_NewArray`, `JS_NewString(Len)`, `JS_NewInt32` / `Float64` / `Bool`, `JS_UNDEFINED`, `JS_NULL` | `object`, `array`, `str`, `Value::number` / `boolean` / `undefined` / `null` |
| `JS_ToCString`, `JS_ToFloat64` / `Int32` / `Int64`, `JS_ToBool`, `JS_IsNumber`... | `to_string`, `to_number`, `truthy`, `kind` |
| `JS_ThrowTypeError` / `ReferenceError`, `JS_EXCEPTION` | `State::error(type, message)` / `raise`, returning `NRes::err()` |
| `JS_IsException`, `JS_GetException` | `Result::status`, `exc_type`, `message`, `stack`; `take_error` after a failed `get` / `set` |
| `JS_DupValue` / `JS_FreeValue` (reference counts) | nothing per value; `pin` / `Ref` for what the host keeps across a run |
| `JS_GetArrayBuffer`, `JS_GetTypedArrayBuffer`, `JS_NewArrayBufferCopy` | `buffer_bytes` (the bytes of a buffer or view, and its element size), `array_buffer` |
| `JS_Eval(..., JS_EVAL_TYPE_MODULE)`, `JS_SetModuleLoaderFunc` | `exec_module(specifier)`, `module_loader` (source and cache name for a specifier and its referrer) |
| `JS_ExecutePendingJob` | `exec` and `call` drain the job queue before they return; with `jobs_on_return` off only `run_jobs` does, as a host that pumps jobs once a frame expects |

A host object (`State::host_object` with a `HostClass`) carries a data pointer with `trace` and `finalize` hooks; its
properties are ordinary ones, and its prototype may be given. `State::job_error` gets the error of a promise job (a line on
`err` otherwise), and `Result::parse_error` tells a source that was refused from a `SyntaxError` it threw.

## Realms

`State::create_realm` makes another global object with built-ins of its own in the same heap, and `State::enter_realm` picks
the one the host's calls work in; a function always runs in the realm it was made in. `ShadowRealm` is the same thing from
JavaScript. A realm costs a start-up (about 10 ms) and lives as long as the `State`; a program with one realm pays nothing.

## Tests

`tests/nfcast-js/run.sh` builds the engine with the host C++ compiler and

- runs every `tests/nfcast-js/cases/*.js` and compares its output with the `.out` next to it, which Node.js 22 wrote
  (`tests/nfcast-js/regen.sh`, each file as a classic script): numbers and their formatting, strings, functions, scopes,
  objects, classes and their fields and private members, control flow, destructuring, arrays, Map / Set / iterators and
  their closing, generators, promises and async functions, async generators, regular expressions, typed arrays, JSON,
  errors, the idioms of MV's `rpg_*.js` (`mv_style.js`), and the evaluator's short cuts against the programs that break
  them (`fast_paths.js`). Each program runs twice: as is, and with a collection at every
  safe point;
- runs `tests/nfcast-js/modules/main.mjs` as a module (a cycle, re-exports, a namespace, top-level `await`, `import()`),
  `tests/nfcast-js/newer/after_reference.js` (built-ins that Node.js 22 does not have: its output was checked by hand)
  and, when naraku's tables are built in, `tests/nfcast-js/unicode/*.js`;
- runs `deep.py`: operator chains of 100,000 terms, and nesting and recursion from C 5000 deep, on a 256 KiB C stack:
  each answers or is refused with an error, none ends the process;
- with `NFCAST_JS_AOT=1`, runs the programs and modules lowered to C++ (see "Ahead of time");
- runs `host.cpp`: natives and their errors, values both ways, the host calling JavaScript and a native calling back, native
  superclasses, host objects, pinned values, promise jobs, buffers shared with the host, the limits.

`tests/nfcast-js/test262.py DRIVER TEST262_DIR` scores the driver on a test262 checkout (not vendored, so not part of
`run.sh`; about 2.5 minutes on 4 cores, each test in a fork of one set-up State): every file in sloppy and strict mode (a module once, as a module), a summary per directory and each file's verdict.

`NFCAST_JS_SANITIZE=1` builds with ASan and UBSan; `NFCAST_JS_FLAGS=-m32` checks 32-bit pointers, and
`NFCAST_JS_FLAGS="-fno-exceptions -fno-rtti"` the embedded targets' flags (`.github/workflows/nfcast-js.yml` runs all four, and once more with naraku checked out).
