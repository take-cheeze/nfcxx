# nfcast-js: an embeddable JavaScript subset on heap frames

`lib/ast/js` is an interpreter for a subset of JavaScript written in plain C++17, a frontend of the nfcast family beside
`nfcast-rb.md` (Ruby) and `nfcast-py.md` (Python). It is made for one consumer first: rpg-maker-clone's RPG Maker MV / MZ
engine (`mruby-mvjs`), whose JavaScript runs on QuickJS today. What that consumer needs shapes it:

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

**This is the first milestone, not a QuickJS replacement yet**: see "What is missing" and "The way to mruby-mvjs" below.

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

**Exceptions** use a handler stack: `TRY_PUSH` records the frame, the handler and the stack depth; a throw cuts back to the
newest handler of the running `run()`. No C++ exception is involved: a helper that throws sets the pending exception and
returns false. A `finally` block is compiled inline at each exit of its `try` (fall-through, the handler that re-throws, and
every `return` / `break` / `continue` that leaves it).

**Variables.** Each variable has its own local slot. A variable a closure captures lives in a cell; which ones are captured
is only known when the function is compiled, so accesses are emitted as local ones and rewritten at the end
(`Compiler::finish`). `let` / `const` start uninitialized (the temporal dead zone); a `for (let ...)` loop gets a fresh cell
per iteration. After compiling, `Compiler::measure` walks the bytecode and computes the stack depth at every instruction:
the deepest is what a call reserves, and two ways to an instruction that disagree are reported as a compiler bug.

## Values and the heap

A `Value` is 16 bytes: a tag (undefined, null, boolean, a double, a string, a symbol, an object) and the payload. All numbers
are doubles. Strings are UTF-16 (`length`, `charCodeAt` and indexing are exact); the host API converts to and from UTF-8.
Property keys are interned strings (atoms) or symbols, compared by pointer; an object keeps its properties in creation order
with an index once there are more than eight. Arrays keep dense elements (a hole is a marker value).

The collector is a precise mark-and-sweep that runs only at the evaluator's **safe point**, the top of its loop in the
outermost `run()`, where every live value is on the value stack, in a frame, a global, a pinned value or what a
`HostClass::trace` marks. Allocation never collects, so a native builds its result without rooting each piece, and a nested
run (JavaScript called from C) does not collect. A host that keeps a value across a call that runs JavaScript pins it
(`State::pin`, `Ref`). `NFCAST_JS_GC_STRESS=1` (`State::gc_stress`) collects at every safe point.

## What is supported

- **Syntax**: `var` / `let` / `const`, functions (declarations, expressions, arrows, defaults, rest, `arguments`), closures,
  classes (`extends`, `super`, static members, accessors, computed names; subclasses of Error, Array, Map, Set and of host
  natives), object and array literals (shorthand, computed keys, methods, accessors, spread, `__proto__`), template literals,
  destructuring (declarations, parameters, assignments, defaults, rest), spread calls, every operator including `**`, `??`,
  `?.` and the logical assignments, `for` / `for-in` / `for-of` / `while` / `do`, labels, `switch`, `try` / `catch` /
  `finally`, automatic semicolon insertion, sloppy and strict `this`.
- **Built-ins**: Object (keys, values, entries, assign, create, defineProperty(ies), get/setPrototypeOf, freeze / seal /
  preventExtensions and their tests, getOwnPropertyNames / Descriptor / Symbols, is, hasOwn, fromEntries), Function (call,
  apply, bind, the `Function` constructor), Array, String, Number, Boolean, Symbol (`Symbol()`, `Symbol.iterator`), Math,
  JSON, Map, Set, the iteration protocol, Error and its six subtypes (`cause`, `stack`), `parseInt`, `parseFloat`, `isNaN`,
  `isFinite`, `globalThis`, `console`, `Date.now()`, indirect `eval`.

## What is missing

Each of these is a `SyntaxError` naming it, or an absent global, not a silent difference:

- Regular expressions (literals and `RegExp`); the string methods take string patterns only.
- Generators, `async` / `await`, Promise and a job queue.
- Modules (`import` / `export`), tagged templates, class fields and private members, `new.target`, `with`, BigInt,
  accessor properties on array indices.
- Typed arrays and ArrayBuffer, Date (beyond `Date.now()`), WeakMap / WeakSet, Proxy, Reflect, Intl.
- Direct `eval` seeing the caller's local variables: `eval` always runs against the globals.

And these differ from the specification on purpose:

- A write to a read-only property, or to a frozen object, is dropped without a `TypeError` in strict code too.
- At the top of a script `let`, `const` and `class` declare properties of the global object like `var` (no dead zone, and
  `const` is assignable there). Inside any block or function they are exact.
- A function declaration inside a block is scoped to the block (as in strict code).
- `toUpperCase` / `toLowerCase` cover ASCII, Latin-1 and the fullwidth forms only; `localeCompare` compares code units.
- `JSON.parse` takes no reviver and `JSON.stringify` no replacer; `String.prototype.replace` expands `$$` and `$&` only.
- `Math.random` is a fixed-seed xorshift: the host seeds `StateImpl::rng` when it wants another sequence.
- `console.log` renders objects in its own compact form, not Node's.

## The host API, next to the QuickJS calls mruby-mvjs makes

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
| `JS_GetArrayBuffer`, `JS_GetTypedArrayBuffer`, `JS_NewArrayBufferCopy` | not yet (typed arrays) |
| `JS_Eval(..., JS_EVAL_TYPE_MODULE)`, `JS_SetModuleLoaderFunc` | not yet (modules) |
| `JS_ExecutePendingJob` | not yet (promises) |

A host object (`State::host_object` with a `HostClass`) carries a data pointer with `trace` and `finalize` hooks; its
properties are ordinary ones.

## The way to mruby-mvjs

In the order the engine's own shims and the MV / MZ runtime need them:

1. Regular expressions (`rpg_core.js` parses note tags and text codes with them; the Tyrano host uses them throughout).
2. Typed arrays and ArrayBuffer with the host's borrowed views (the WebGL and canvas bindings).
3. Promise and the job queue, then `async` / `await` and generators on the frames that already live on the heap.
4. Direct `eval` over the caller's scope (damage formulas and script commands read locals such as `a`, `b`, `v`).
5. Date, WeakMap, modules for MZ's loader, then a build of `mruby-mvjs` against nfcast-js behind a switch, compared frame by
   frame with the QuickJS build.

## Tests

`tests/nfcast-js/run.sh` builds the engine with the host C++ compiler and

- runs every `tests/nfcast-js/cases/*.js` and compares its output with the `.out` next to it, which Node.js 22 wrote
  (`tests/nfcast-js/regen.sh`, each file as a classic script): numbers and their formatting, strings, functions, scopes,
  objects, classes, control flow, destructuring, arrays, Map / Set / iterators, JSON, errors, and the idioms of MV's
  `rpg_*.js` (`mv_style.js`). Each program runs twice: as is, and with a collection at every safe point;
- runs `host.cpp`: natives and their errors, values both ways, the host calling JavaScript and a native calling back, native
  superclasses, host objects, pinned values, the limits.

`NFCAST_JS_SANITIZE=1` builds with ASan and UBSan; `NFCAST_JS_FLAGS=-m32` checks 32-bit pointers, and
`NFCAST_JS_FLAGS="-fno-exceptions -fno-rtti"` the embedded targets' flags (`.github/workflows/nfcast-js.yml` runs all four).
