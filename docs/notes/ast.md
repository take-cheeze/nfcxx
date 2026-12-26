# nfcast: a self-specializing AST interpreter, a tier that compiles numeric kernels, and inlining (milestones 1 to 3)

`lib/ast` is an interpreter for a Lua 5.4 subset written in C++ and built by nfcxx. It is the first of three steps towards
what GraalVM's Truffle does for a language; the first two and, at the AST level, the third are done:

1. **An AST evaluator whose nodes specialize themselves** (this note). The source becomes a tree of nodes that evaluate
   themselves. A node starts generic, looks at the types that reach it, and replaces itself in its parent by a specialized
   node (integer addition, a table field with an inline cache, a call of a known kind). A specialized node guards what it
   assumed and replaces itself by the generic node when the guard fails.
2. **Tiering** (the section "Tiering" below; off unless a `State` is given options). A hot function that is a numeric kernel
   is lowered to C++, compiled by the nfcxx driver into a shared object (cached on disk by a hash of the source, loaded with
   `dlopen`: the path of `nfceval`, `eval.md`) and called in place of the tree. What the compiled code assumes is checked at
   every entry, and a run that fails half way is redone in the interpreter, so the compiled code never has to produce an error
   itself. `fib(32)` takes 0.03 s instead of 0.93 s on the gcc back end once the code is compiled (a compile of a small unit takes
   about 0.2 s on either back end). A hot loop of a function that is called once (or of the main chunk) is compiled alone and taken
   over in the middle of the call (on-stack replacement, "Loops" below).
3. **Inlining of small script functions at the AST level** (the section "Inlining" below): a hot call site evaluates a private
   clone of a small callee's body instead of calling it. Not done, and out of scope here: host functions inlined by the C
   compiler when the generated code can see their bodies. That works today for ordinary C++: a loop calling an `inline`
   function from a header compiles to a loop without a call on both back ends (checked by disassembling the object). What is
   missing is registering host functions by header and symbol instead of as type-erased callables.

There is no partial evaluation: that needs the interpreter to be data for a compiler, which nfcxx does not have. The
existing mruby, Lua and CPython backends of `nfcpoly` (`poly.md`) are bytecode VMs used as they are; this engine is the
fourth language of `nfcpoly`, `"ast"` (alias `"nfcast"`), with Lua syntax.

```cpp
nfcpoly::Context ctx;
ctx.bind_fn("scale", &scale);
int r = ctx.eval<int>("ast", "local s = 0 for i = 1, 100 do s = s + scale(i) end return s");
```

On its own (no nfcpoly):

```cpp
nfcast::State S;  S.open_libs();
std::string err;
nfcast::Closure* chunk = S.load("return 1 + 2", "snippet", &err);
nfcast::Rets out;
S.call(nfcast::Value::function(chunk), nullptr, 0, out);   // out.first() is the integer 3; a script error is a nfcast::Thrown
```

Tests: `tests/ast/run.sh` (the engine, its tier and its inlining on their own, both back ends, in CI) and `tests/poly/run.sh`
(the shared suite of every language, plus `ast_tests()` and the cross-language checks, with `POLY_LANGS=ast` to run only this
one). The engine needs nothing built: the six `lib/ast/nfcast_*.cpp` files, `nfcast_bytecode.cpp` and
`tools/lua54bc/lua54_chunk.cpp` (the reader of binary chunks) plus `-I lib/ast` (`nfcast_inline.inc` is included by
`nfcast_nodes.cpp`; the tier needs the nfcxx driver only when it is switched on).

## Layout

| File | Contents |
| --- | --- |
| `nfcast.hpp` | the public API: `Value`, the heap objects, `State`, `Thrown`, `HostObject` / `HostMember` |
| `nfcast_impl.hpp` | internals shared by the files: `Proto`, `Frame`, `Node`, the node factories, the operator slow paths |
| `nfcast_core.cpp` | strings, tables, the heap and its collector, `State`, errors, number and string conversion |
| `nfcast_ops.cpp` | metatables, the slow path of every operator, calls |
| `nfcast_parse.cpp` | lexer, recursive-descent parser, name resolution, constant folding |
| `nfcast_nodes.cpp` | the node classes and the specialization |
| `nfcast_inline.inc` | inlining: the cloner, the inlined call nodes, the rules (included at the end of `nfcast_nodes.cpp`) |
| `nfcast_lib.cpp` | `State::load` and the standard library |
| `nfcast_bytecode.cpp` | Lua 5.4 binary chunks: the decoder into `Proto`s, the register machine (`BcBody`), the stack-access functions (section "Bytecode") |
| `nfcast_tier.cpp` | the tier: lowering, types, source text, the compile and its cache, the entry guards, the hooks, the takeover of loops |
| `nfcast_tier.hpp` | what the tier shares with the engine: the hooks (a call, a loop iteration, a loop's entry and edge) and `TierView` (a node as the tier sees it) |
| `nfcast_tier_view.inc` | `#include`d by `nfcast_nodes.cpp`, where the node classes are: turns a node into a `TierView` |
| `nfcast_tier_rt.h` | the numeric operators, written once for the interpreter and for the generated code |
| `../eval/nfceval_build.hpp` | finding the driver, the cache directory, running the driver, `dlopen`: the half of nfceval that the tier shares |
| `../poly/nfcpoly_ast.cpp` | the `nfcpoly` backend |

## Values and the heap

A `Value` is 16 bytes: a tag and an integer, a double or a pointer. Nil, booleans, 64-bit integers (wrapping) and doubles are
plain; strings, tables, functions (script closures and native functions), boxes for captured locals and host objects are heap
objects in one list. Strings up to 40 bytes are interned (equal contents, equal pointer, which is what makes a field lookup a
pointer compare); longer ones are compared by content. A table has an array part for the keys `1..n` and a hash part with open
addressing; removing a key leaves a dead key that `next` can still find, so a loop may clear fields while it runs.

The collector is a precise stop-the-world mark and sweep. The roots are the interpreter stack (`[stack, top)`), the globals,
the string metatable, the pins the host holds (`State::pin`, which a `nfcpoly::Value` uses), and the values native code
registers in `extra_roots`. It runs only at **safe points**: entering a script function, an iteration of a loop, and
`collectgarbage()`. So a node that holds a collectable value in a C++ local while it evaluates another operand roots it first by
pushing it on the stack (`Pushed`), and the arguments of a call are evaluated straight onto the stack above the callee.
Allocation never collects, which is why a native function can build a result without rooting every piece. The strings the
nodes refer to are constants of their function (and of the functions nested in it, whether or not a closure of the inner one
exists yet), marked through the closures. `NFCAST_GC_STRESS=1` (or `State::gc_stress`) collects at every safe point; the
tests run every program that way. The next collection starts at `State::gc_pause` percent (200; `collectgarbage("setpause")`) of
what the last left. Memory the collector does not allocate counts too when the host reports it (`State::adjust_bytes`,
`State::host_bytes` for a host object's buffers). `State::memory_limit` (`NFCAST_MEMORY_LIMIT`) is a ceiling: above it, a safe point
collects and raises "not enough memory" if that was not enough (see [luajit.md](luajit.md), "Garbage collection").

A host object is a `HostObject` the host subclasses (its class key, its members, how it prints and compares) and the collector
deletes when it is unreachable. A `HostMember` is a property or a method. The nodes cache the member of the last class they saw.

## Specialization

Every dispatching node is a family: an uninitialized node, the specialized nodes, a generic node.

| Family | Specialized for | Guard that fails to the generic node |
| --- | --- | --- |
| arithmetic and bitwise | two integers; two numbers | a non-number (a string, a table with a metamethod) |
| `<` `<=` `>` `>=` | two integers; two floats | anything else |
| `t[k]` | a table and an integer key (the array part) | other types, or a hole with a metatable |
| `t.name` | a table (the index of the hash node, checked by key); a host object (member cached by class) | other types |
| `t[k] = v`, `t.name = v` | the same | other types, a metatable with `__newindex` |
| `f(args)` | a script closure; a native function | anything else (a `__call` object) |
| `obj:name(args)` | a table; a string (the string library); a host object (member cached by class, called without making a function value) | other types |
| `f(args)`, `obj:name(args)` after the site has called a small script function a few times | the body of that function inlined (see "Inlining") | a callee that is not a closure of the same function |

The uninitialized node does its first evaluation by choosing and replacing itself (`respec`), then finishes the evaluation in
the new node (`compute`, `get`, `put`, `run_with`), so the operands are evaluated once. A replaced node stays alive in the
arena of its function, because an activation may still be inside it. The rewrites are visible: `State::stats` counts
`rewrites`, `deopts` (a specialized node giving way) and `generic_ops` (slow paths taken), and `tests/ast/engine.cpp` checks
that an integer loop takes no slow path, that a float reaching an integer addition costs exactly one deopt and then runs on
float nodes, and that table fields and the array part stay off the slow path. `for ... in pairs(t)` and `ipairs(t)` run as
cursor loops over the table when the iterator is the original `next` or the `ipairs` iterator.

The parser folds constants like Lua's compiler does (`2^53`, `-1`, `1 << 62`; not a division by zero, and not a result that is NaN
or a float zero), which also matters for the names in error messages.

## Feedback

An arithmetic or comparison node does not specialize on the first operands it sees; it records their types first (indexing and
field reads do the same, see below). Each observation is classed:

| Class | Operands | Specialized to |
| --- | --- | --- |
| int | two integers | the integer node (arithmetic other than `/` and `^`, bitwise ones included); the number node for `/` and `^`; the integer comparison |
| float | two numbers with a float among them (arithmetic); two floats (comparison) | the number node (arithmetic, not bitwise); the float comparison |
| other | anything else: strings, tables, a bitwise operator on floats, an integer and a float in a comparison | nothing: the generic node |

The uninitialized node becomes a profile node (`ArithProfile`, `CmpProfile`) that counts `feedback_records`, keeps the classes seen
and computes each result the way the specialized node would (integers and numbers do not count as `generic_ops`). After
`State::feedback_warm` observations that agree (default 2; set `State::feedback_warm` in code), it installs the node for their class
(`speculations_installed`) and records nothing more. Two kinds of operand, or an "other" observation, make the node give up for good:
it becomes the generic node (`feedback_generic`). Nothing was speculated then, so that is not a deopt. Once a node has
specialized, the guards and deopts of the table above apply: a failed guard is a `deopts`. When the operands that failed are
numbers of the other kind (a float at an integer arithmetic node, or two integers or two floats at the comparison that had the
other kind), the node re-profiles: it
becomes a profile node again, records the operands, and specializes to their new type after `feedback_warm` agreeing observations
(`reprofiles`, then `speculations_installed` for the new node). A node re-profiles at most `State::reprofile_max` times (2, set in
code); a further numeric deopt leaves it generic for good (`feedback_generic`). Operands that are not numbers (a string, a table,
a bitwise operator on floats) and mixed observations during a re-profile give up as before: the generic node, no re-profile.
`feedback_warm = 1` (or 0) specializes at the first operands, as the engine did before feedback: no profile nodes, no records, one
speculation per node, and a numeric deopt goes straight to the number node with no re-profile.

The counters: `feedback_records` (observations taken by nodes that had not specialized, re-profiles included), `speculations_installed`
(integer, number and comparison nodes installed from recorded operand types, after a re-profile too; not the number node of a
deopt with `feedback_warm = 1`), `feedback_generic` (profile nodes that gave up, and nodes past the re-profile bound), `reprofiles`
(deopts on numbers that sent a node back to recording). `tests/ast/engine.cpp` ("type feedback") checks an integer loop (two records,
one speculation, no deopt), a float loop, mixed operands at one node (gives up, no deopt, correct sum), strings, an operand that
turns float after the node speculated (exactly one deopt, one re-profile, the number node after it, and the right sum), an integer
loop that turns float for the last 40 iterations (one deopt, one re-profile, no slow path), the same with `feedback_warm = 1` (one
deopt, no re-profile), comparisons, a comparison whose operands change type every 20 iterations (three deopts, two re-profiles, a
give-up, and the right count), and the threshold knob at 3 and at 1.

Indexing and field reads take the same route, on the classes of their keys and receivers. An index node (`t[k]`) classes its
operands as a table at an integer key (the array-part node, `IndexArr`), a table at a string key (`IndexStr`, a hash-part lookup
with the node of the last lookup cached, guarded by the key's string object), or anything else (generic). A field node (`t.name`,
whose key is always the constant name) classes its receiver as a table (`FieldTab`, the cached slot) or a host object
(`FieldHost`), or anything else (generic). The profile nodes (`IndexProfile`, `FieldProfile`) read as the specialized nodes do,
so they count no generic read; a deopt on the other key kind (an integer node given a string, or the reverse) or the other receiver
kind re-profiles under the same bound (`reprofile_max`), and a deopt with `feedback_warm <= 1` goes to the generic node, as these
nodes did before feedback. A cache miss inside `FieldTab` or `IndexStr` refills the cache and is not a deopt. The counter
`generic_reads` counts the reads that the generic nodes (`IndexGen`, `FieldGen`) make. `tests/ast/engine.cpp` checks, in the same
section, an integer-keyed read loop (two records, one speculation, no generic read), a field read loop (two records, one
speculation, no generic read), a key kind that changes once (one deopt, one re-profile, the string node after it, the right sum)
and one that changes every 20 iterations (three deopts, two re-profiles, a give-up, and 140 generic reads after it).

Not done: no feedback for calls, methods or assignments to them; they still specialize on the first observation.
Nothing counts the observations that a specialized node does not make, so a node that re-profiles sees only the operands of the
observations it records. The tier compiles from the tree and does not read the feedback. Unary operators, `..` and `==` do not record.

## Inlining

Milestone 3, at the AST level: a call of a small script function is replaced, at the call site, by a private copy of the
function's body. `lib/ast/nfcast_inline.inc` has the code (textually included at the end of `nfcast_nodes.cpp`, because the
node classes it clones live in that file's anonymous namespace).

**When.** A call site `f(args)`, or a method call `obj:m(args)` whose receiver is a table, counts the executions in which the
callee was a script closure (`State::inline_warm`, 2 by default). At the count it asks whether the callee is a candidate; if so
the node rewrites itself into an `InlineCall` / `MethodInline`, and the executions after that one are inlined. A site that
asks once and is refused is not asked again. The first execution of a site (the uninitialized node) and the one that rewrites it
are ordinary calls.

**What is a candidate.** A script closure that is not a vararg function, has at most 16 parameters and locals, and whose body
clones to at most 64 nodes out of: constants, locals, upvalues, globals, arithmetic / comparison / logic / concatenation, field
and index reads and writes, table constructors, calls and method calls (which become uninitialized call nodes of their own),
local declarations, assignments (single or multiple; local, upvalue, global, field, index targets), `if` chains, `return`, and
the loops: `while`, `repeat`, numeric `for`, generic `for` (and `break`). Not candidates: a body with a function expression or a
local function (a closure would capture the callee's frame), `...`, or any node class the cloner does not list (so a node class
added later is refused until someone teaches the cloner about it). **Why loops and multiple assignment are fine** (they were
refused in the first version, as untested rather than unsound): the clone runs in a `Frame` of its own that is linked like a
real call's, so a loop sees what it sees in a real call: its slots (the loop variables and the hidden slots of a generic `for`
are slots of the callee, which the frame has), `break` and `return` travel up the clone as the codes the block nodes already
pass, the collector's safe point at every back edge (`loop_edge`) finds the inlined frame on the chain, an error inside a loop has
the callee's position and traceback entry, and `tier_backedge` counts the iteration for the callee's prototype exactly as for a
real call (it reads the parameters of the frame, which is why a body with a loop keeps its arguments in their slots, see
"Arguments"). The node limit (64) still applies, so only small loops are inlined; what a loop saves is the same call overhead
once per call, which is why this matters for helpers called often with a short loop (a sum, a search, a swap). A callee that is a native function, a host method, an object with `__call` or a string
method is not a script closure and is never inlined; a method call whose receiver is not a table is not inlined either.

**What runs.** The inlined call does what the call node did (the callee expression first, then the arguments left to right
onto the interpreter stack, extra arguments evaluated and dropped, missing ones nil, a multi-valued last argument expanded;
see "Arguments" for how the cheap ones are done), then checks the guard, then evaluates the clone in a `Frame` of its own that sits on the C++ stack and is linked into
`State::cur` like the frame of a real call: the callee's closure, its arguments in place on the stack as its first slots, its
other locals above them, the depth counted and the collector's safe point at the entry. A body that is a single
`return <expr>` is evaluated as the expression, without a block, a return node or a results vector (a longer body keeps its block
and return nodes and the results vector). What the inlined call saves is therefore the call itself (the dispatch and the call
set-up, for a single `return` also the block, the return node and the results vector), and what it adds is a private,
per-site profile: the clone is made from the callee's tree in the *uninitialized* form (a specialized arithmetic node becomes
the uninitialized arithmetic node again, a field cache is empty), so it specializes on what this site sends it. A helper that
sees integers at one site, floats at another and strings at a third has an integer, a float and a generic copy, where the
shared tree gives way to the generic nodes for all three (`tests/ast/engine.cpp` counts the slow paths of exactly this).

**Arguments.** An argument that is a read of a local that is not boxed, of an upvalue, or a constant is pure: it runs no script
code, allocates nothing, and nothing can change what it reads before the callee starts. The site keeps a plan with one entry
per argument (`ArgPlan` in `nfcast_inline.inc`): such an argument is copied into its slot straight from its source, without the
virtual call to the argument node and the generic loop of `push_args`; any other expression is evaluated as before, in order, and
an expression that follows is evaluated with the earlier values rooted on the stack. An extra argument (beyond the parameters)
that is pure is not evaluated at all.

**Parameter substitution.** When the argument is a local or a constant, the parameter is never written by the body (no
assignment, no multiple assignment, no declaration or loop variable on its slot, found by a first dry clone of the body) and the
body has no loop, the clone does not read the parameter from the callee's frame: its `LocalNode` is replaced, in the clone, by a
`SubstLocal` that reads the caller's local (the frame `up` links back along the chain; `S.cur` is the caller's frame when the
callee's frame is made, so `prev` is the frame of the site, and a site inside a clone whose argument was itself substituted
reads two or more links back) or by a `SubstConst` that holds the constant. The slot of the callee is set to nil only so the
collector sees a valid value, and the argument is not evaluated or copied. Why it is sound: a local that is not boxed is written
by nobody but its own function, which is suspended for the whole call (a boxed one, captured by a closure, is not substituted: its
node is evaluated at the call like before; tested with a callee that changes it); a constant cannot change; an upvalue can (the
callee may call something that assigns it), so an upvalue argument is copied but never substituted; a global is not pure (it
can have `__index`) and is evaluated like any expression. Both substitute nodes describe themselves as `local 'x'` with the
callee's name for the parameter, so the messages of errors do not change (`attempt to perform arithmetic on a nil value (local
'x')` whatever the caller passed). When the guard fails the callee that runs for real needs the values in its slots:
`restore_args` copies them from the sources (they are still there) before the call, for the call site and the method site. A body
with a loop keeps its arguments in their slots because `tier_backedge` reads the parameters of the frame to decide what to compile.
A method call substitutes its explicit arguments, not the receiver (which is evaluated once and stored like before).
`State::stats.inline_substituted` counts the arguments substituted when a site is rewritten. What it saves: the store and the read
through a frame slot per argument and the evaluation of the argument node (callgrind: about 7 million of 244 million instructions in
the `helpers`-style loop of `bench/helpers.lua`, on top of 7 million for the plan itself, see "Speed").

**The guard** is the callee's `Proto::uid`, a number that is never reused (an address is: a collected function's proto can be
freed and another allocated in its place). It identifies the function, not the closure: closures of one function with different
upvalues pass it and read their own, because the clone's upvalue nodes read through the frame's closure. A value that does not
pass (another function, a native, a table with `__call`, nil, a method that changed under a method site) counts a deopt and
rewrites the node back. When the new value is a closure, the site becomes the plain call node of a closure again, with the
count of executions restarted, and is looked at for inlining again: a site that sees a function after another (a helper
replaced, a callback that differs between phases of the program) is inlined for the new one. This is bounded, `kInlineMaxRetry`
= 3 times per site (the count travels with the node through the rewrites), because a site that alternates between two functions
would otherwise pay for a clone at every change; after that, or when the new value is not a closure, it becomes the generic call
node and the site is not inlined again. (Tested: 200 calls that alternate between two functions at one site rewrite it 4 to 7
times in all, counting the other sites of the same program, not 100.)

**Why a frame of its own.** The obvious design is to evaluate the clone in the caller's frame, with the callee's slots renumbered
into slots added to the caller's `Proto`. That is unsound for the activations that are already running: a frame has the size it
was entered with, so slots added later overlap the temporaries of the evaluation in flight (the arguments of a call being built,
a rooted table). It would also lose what makes the inlined call invisible: the position `chunk:line:` of an error must be the
callee's even when the callee comes from another chunk, `error(msg, 2)` must blame the call site, a traceback must have an entry
for the callee, and the depth limit must count it. A frame of its own gives all of that for free, because everything that
looks at the frame chain (`rt_error`, `where`, `traceback`) finds the same chain as for a real call. The price is the frame
set-up, part of the roughly 100 instructions an inlined call still costs (see "Speed").

**Recursion and growth.** A function may occur at most twice in a chain of inlined bodies (a recursive call is unrolled once,
the copy's own recursive call stays a call), a chain has at most four frames, a function takes at most 8192 nodes of clones in
all (the size of the function itself does not matter), and every inlined call counts against `State::max_depth`, so runaway recursion is still a
`stack overflow` after the same number of nested calls with and without inlining (tested: the engine counts the nested calls
both ways). Nested inlining arises by itself: the clone of a function whose body calls a small function contains an
uninitialized call node, which becomes an inlined call when it is hot (tested for chains of six calls; the exact limits of two
occurrences and four frames are not tested, only that a recursive function is unrolled a few levels and not without end).

**Collector.** The clone belongs to the arena of the function that owns the site (the nodes it creates when it rewrites itself
too: `owner_proto` skips the inlined frames), and the strings its nodes refer to are added to that function's constants. Both
are defensive: while a clone can run, the callee's closure is on the stack and the callee's own constants are marked, and no test
can tell the difference (removing either keeps every check green; see "Verification").

**Switching it off.** `NFCAST_INLINE=0` in the environment, or `State::inlining = false` before a script is loaded
(`NFCAST_INLINE_WARM=n` / `State::inline_warm` sets the count; 0 means never). The setting is read when a site is created and
when it reaches its count, so changing it later does not take back a site that was already rewritten. Counters:
`State::stats.inlined_sites` (sites rewritten), `inlined_calls` (calls run as inlined bodies), `inline_declined` (sites that were
looked at and left as calls), `inline_substituted` (arguments the clones of rewritten sites read where they are); a guard that
fails counts in `deopts`.

**What the tier does with it.** `InlineCall` and `MethodInline` are ordinary call nodes (`CallBase`, `MethodBase`) that hold an
`InlineBody`: the callee's `uid`, and the clone of the body or of its single return expression. The tier lowers an `InlineCall`
as the call it was (`nfcast_tier_view.inc` sees a `CallBase` with `fn_` and `args_` and ignores the clone), so the callee is found
and checked at every entry like at any other call and a function whose sites were inlined is still a candidate for the tier. A
call that is inlined does not go through `call_closure`, where the tier counts calls and enters compiled code: such calls do not
count towards the callee's threshold, and when the interpreter reaches an inlined site it runs the clone even if the callee was
compiled meanwhile. That is the case where the tier gains little anyway (a small callee without loops called from interpreted
code; inlined bodies have no loops). `MethodInline` is a method call on a table, which the tier does not compile (such a function
is ineligible with or without inlining). The configurations "tier+inline-early" of `tests/ast/run.sh` run every program with
both, with every site rewritten at its second call and every function compiled at its first.

**Not done, and out of scope.** Host functions inlined by the C compiler when the generated code can see their bodies (the
remaining half of the third step above) still needs host functions registered by header and symbol; this milestone does not
touch it. Inside the engine: no closures and no `...` in an inlined body; no substitution of an upvalue
or global argument, of the receiver of a method, or when the body has a loop (all explained above); no folding of a substituted
constant into its consumers (`sq(3)` still multiplies two constant nodes); the clone is made once, from the callee's tree at that moment, and does not follow later changes to it
(the tree only ever rewrites itself into equivalent nodes, so the copy stays correct, only possibly less specialized).

## Errors

A script error is the C++ exception `nfcast::Thrown` carrying the error value, so it unwinds the C++ frames of the host it
crosses and runs their destructors (the same exception runtime as every other `throw`; a bound function lets it pass). A
traceback is recorded only when nothing in the script can catch it (no `pcall` active). Messages and positions follow Lua
5.4.9 down to the details that differential testing found: `chunk:line:` prefixes, `(local 'x')` / `(field 'y')` /
`(upvalue 'z')` / `(constant 'k')` / `(method 'm')` names (including that Lua names the operand of `and` / `or` only where it
resolved the condition at compile time), `bad argument #1 to 'rep'` with the name used at the call site (the qualified
`string.rep` when `pcall` calls it, and no position then), `calling 'm' on bad self`, `error` levels counting the native
frames between script frames, and the `string` metamethod messages for arithmetic on strings
(`attempt to add a 'string' with a 'number'`).

The backend follows the exception rules of `poly.md`: errors it raises are tables `{class, message}` with a `__tostring`, a host
exception inside a script travels in the table's `host` field as a `std::exception_ptr`, and one that nothing rescued comes out
of `eval` as the original C++ exception. Runaway recursion is `stack overflow` after 1500 nested script calls
(`State::max_depth`): the evaluator recurses on the C++ stack, about a kilobyte per script call. An inlined call (below) has a
frame in this chain like any other, so positions, `error` levels, tracebacks and the depth limit do not depend on whether a call
was inlined.

## The language

Lua 5.4 syntax and semantics: integers and floats with Lua's conversion and comparison rules, strings with the escapes, long
brackets and Lua patterns (`find`, `match`, `gmatch`, `gsub` with string, table and function replacements), closures with
a fresh local per loop iteration, varargs, multiple results, metatables (`__index`, `__newindex`, `__call`, `__tostring`,
`__eq`, `__lt`, `__le`, `__len`, `__concat`, `__unm`, `__bnot`, the arithmetic and bitwise events, `__pairs`, `__metatable`,
`__name`), `<const>`, `pcall`, `xpcall`, `error` with levels, `load` of a string. The libraries are base, string (`len sub upper
lower reverse rep byte char find match gmatch gsub format`), table (`insert remove concat unpack pack move sort`) and math
(`random` is Lua's xoshiro256**, so a seeded sequence equals Lua's).

On top of 5.4, the parser takes the LuaJIT 3.0 syntax (`c ? a : b`, `a?.b`, `a ?? b`, `! && || !=`, `~>>`, compound assignment,
`continue`, `const`, short functions `|a| -> e`, `...name`, underscores in numbers, `# line` directives), and `bit`, `table.new`
and `table.clear` are there as in LuaJIT. `NFCAST_EXT=0` (or `State::ext_syntax = false`) turns both off. The 3.0-only parts are
there too: compound assignment calls its metamethod with a third argument `true`, and `...name` is not built as a table when it is
only indexed. `NFCAST_BIND=1` (`State::bind_globals`) binds library fields such as `math.sqrt` at load, which the tier and the JIT
then compile. See [luajit.md](luajit.md).

Not there: coroutines, `goto` and labels, to-be-closed variables (`<close>`), `__gc`, `__close` and weak tables (`__mode` is
ignored), `utf8`, `string.pack` / `unpack`, `io`, `os`, `package`, `debug`, `dofile`, `loadfile`, a custom environment for
`load`, a function as the argument of `load`. Differences that a program can see: `table.sort` is a merge sort (stable, never reads out of bounds whatever the comparison does);
the order of `pairs` over a hash part differs from Lua's (the array part first, then the nodes); `xpcall`'s handler runs
after the stack has unwound, so it cannot inspect it; `collectgarbage("step")` always collects and returns `true`; the
table functions treat a table without a metatable raw and respect `__index` / `__newindex` / `__len` otherwise; `==` on two
host objects of one class compares the C++ objects; strings compare as bytes.

**Tail calls** are proper ones. `return f(args)` (a call that is the whole of a `return`, a method call included, not `return (f(x))`)
marks its call node (`Node::tail`, set by `ReturnNode`, kept by every rewrite of the node). When the callee turns out to be a script
function (or an object whose `__call` is one), the node does not call it: it moves the callee and its arguments to the bottom of the
running frame (`tail_closure`) and returns; `call_closure` sees `Frame::tail_cl` after the body returned and runs the new function in
the same `Frame`, in a loop, so a chain of tail calls takes neither C++ stack nor interpreter stack nor depth, and the caller is gone
from the frame chain: `error(msg, 2)` blames the caller of the function that made the tail call, as in Lua, and a traceback says
`(...tail calls...)` after the entry of a frame that was entered that way. A native callee is called as usual (Lua keeps the caller's
frame for those too). The tier is asked about the callee again each time round the loop, like for a call. Two consequences for
the inliner: a tail site is never inlined (the inlined frame would sit above the caller's), and a callee whose body has a `return f(x)`
is not a candidate (a clone cannot replace its frame); both are decided in `nfcast_inline.inc` and `CallUninit` / `MethodTab`.
Native code made by the tier recurses in C, except for tail calls: a tail call of the function to itself is a jump in the native code
(`Gen::self_tail`, see "Tiering"), and so is a tail call of another function of the same unit with the same result type (`Gen::tail_jump`),
so a tail recursion of any depth between kernels runs in one entry too. A tail call between functions with results of different types still
recurses in C: a tail recursion of that kind deeper than the depth limit bails out of it, and the interpreter then runs it in constant stack.

An error message about a value read with a computed key (`t[k].x` with `t[k]` nil) says `(field '?')` as Lua's does, `t[1]` says
`(field 'integer index')`; and the errors of integer division and modulo by zero when an operand is a string have no position, like
Lua's (the string metamethod raises them). What is still different in error messages: a `<const>` local used as a key
(`local k <const> = "a"; t[k].x`) is a compile-time constant for Lua's compiler, which names it (`field 'a'`), and a variable here.
A numeric `for` loop follows Lua's `forprep` with a NaN: a float loop whose start or limit is NaN runs its body once, an integer loop
with a NaN limit does not run when it counts up and counts down to `math.mininteger` otherwise.

`x - 0` with an integer constant zero is `x + 0`, as Lua's compiler codes it (`OP_ADDI` with the constant negated, `finishbinexpneg`
in lcode.c): for `x = -0.0` it gives `0.0`, where a zero in a variable or the float constant `0.0` gives `-0.0`. The constant may be
folded (`x - (1 - 1)`) or a `<const>` local that Lua's compiler holds as a constant (the last name of its declaration, with a
constant value). The parser builds the addition and marks it (`Node::sub_zero`), so the specialized nodes, the C tier and the JIT all
add; the generic path subtracts when the left operand is not a number (a string, or `__sub`, which gets the zero). An argument
error of a library function names the argument the reference implementation names when several are wrong: `math.fmod(nil, nil)`
says #2 (C's `fmod` gets its arguments from two checks in one argument list, which gcc evaluates from the right; the engine checks
the second first, in two statements, so its own compiler has no say), `table.move` checks its numbers before its tables.
`tests/ast/cases/sub_zero.lua`, `lib_arg_order.lua`.

### Lua 5.1

`State::lua51` (set before `open_libs`; `NFCAST_LUA51=1`) runs programs written for Lua 5.1. A numeral is a float, and so is what
the library computes from one, so arithmetic is 5.1's: `100 / 2` prints `50`, nothing wraps around, `5 % 0` is NaN. An integer
argument is truncated (`string.format("%d", 3.7)`), `goto` is a name, an unknown escape stands for its character (`"\/"`), and a
function with `...` has the table `arg`. The libraries get `unpack`, `loadstring`, `string.gfind`, `table.getn`, `maxn`, `foreach`
and `foreachi`, and `math.mod`, `pow`, `log10`, `atan2`, `sinh`, `cosh`, `tanh`, `deg`, `rad`, `ldexp` and `frexp`. Not there:
`setfenv`, `getfenv`, `module`, `require`, and what nfcast has in neither mode (coroutines, `os`, `io`). 5.4's own syntax and
functions stay available, and error messages are 5.4's. The tests (`tests/ast/lua51`) are compared with a real Lua 5.1.

### Without the native tiers

A program that cannot compile or load code at run time (a browser, a console) links `lib/ast/nfcast_notier.cpp` in place of
`nfcast_tier.cpp`, `nfcast_jit.cpp` and `nfcast_jitprof.cpp`. `State::enable_tier` does nothing then, and `NFCAST_TIER` is ignored.

## Tiering

The tier is **off unless a `State` is given options**: `nfcast` itself has no run-time dependency on the nfcxx driver, and the
default `State` never starts a process.

```cpp
nfcast::State S;  S.open_libs();
nfcast::TierOptions t;     // Sync, 2000 calls or 50000 loop iterations; the driver is found the way nfceval finds it
S.enable_tier(t);          // t.mode = nfcast::TierOptions::Async: compile in the background (a child process)
```

For the test drivers the environment does the same when the `State` is created: `NFCAST_TIER=sync|async|0`,
`NFCAST_TIER_THRESHOLD=n` (calls and loop iterations; the tests use 1), `NFCAST_TIER_CACHE=dir`, `NFCAST_TIER_RT=dir` (where
`nfcast_tier_rt.h` is, if not next to `nfcast_tier.cpp`), `NFCAST_TIER_DEBUG=1` (what it compiles, loads and refuses, on stderr),
`NFCAST_TIER_COUNT=1` (take part in a count run: "Counts per line", "The C tier"),
`NFCAST_TIER_JIT=pathb` (the units' code is made in the process by pathb-jit, "In process through pathb-jit"; with it
`NFCAST_TIER_DIRECT=0`, `NFCAST_TIER_UPGRADE=1`, `NFCAST_TIER_JIT_LIB=path`),
`NFCAST_TIER_STORE_LOG=n` and `NFCAST_TIER_STORE_CKPT=n` ("Table stores in the C tier"),
`NFCAST_TIER_PROFILE=1` (the compiled functions call the profiler runtime on entry and exit, the shared objects depend on
`libnfcxx_prof.so` (built once into the cache from `lib/prof`), the compiles use the gcc back end, and the cache key includes the flag;
`NFCXX_PROFILE` names the file the records go to. The process has one runtime, so a run that compiles several units writes one profile
of all of them; `tests/ast/profile/two.lua` checks it);
the driver is `$NFCXX`, else `<repo>/nfcxx`, else `nfcxx` on `PATH`. `State::tier_state(fn)` says what became of a function
(`cold`, `compiled ii->i`, `ineligible: why`, `failed ...`), `State::tier_wait()` waits for the compiles that are running. The other
fields of `TierOptions` are `threshold` and `loop_threshold`, `jobs` (compiles running at once in `Async`), `driver`, `cache_dir`,
`rt_dir` and `timeout`, and those of the pathb-jit route: `route`, `direct`, `upgrade` and `jit_lib`.

### When, and what

Every call of a script function that no compiled code served counts for it, and so does every iteration of its loops (a second
counter). When one reaches its threshold, the function is looked at: if it is a numeric kernel it is lowered for the types of
the arguments of that call (of its parameters as they are when a loop triggers it), compiled, and its next calls with arguments
of those types run as native code. A function has up to four versions (other argument types); a call that no version fits runs
in the interpreter and counts towards the next one (the count starts again at every compile, so another set of argument types
has to earn its own). A function that is not a kernel is looked at three times, with growing
gaps, and then left alone for good (`tier_ineligible` counts it once).

A **numeric kernel** is a function whose body has only:

| In the body | |
| --- | --- |
| parameters, locals, loop variables | integers, floats, booleans, or numbers of either kind (below); **one type for the whole function** per variable |
| constants | integers, floats, `true`, `false` |
| arithmetic `+ - * / // % ^`, unary `-` | with the interpreter's integer and float rules (wraparound, `//` and `%` rounding down, `/` and `^` always float, `x // 0.0`) |
| `& \| ~ << >> ~x` | on integers, and on numbers of either kind (a float with an integer value is converted; any other abandons the run); not on a float that is one for certain |
| comparisons, `== ~=`, `and`, `or`, `not` | an integer against a float is compared exactly; `and` / `or` on booleans, or as conditions |
| `local`, assignment (also several at once), `if` / `elseif` / `else`, `while`, `repeat`, numeric `for` (integer and float loops), `break`, `return` with one value or none | |
| reads of upvalues and globals | numbers and booleans, read again at every entry |
| assignments to upvalues | numbers and booleans; made on copies and written to the upvalues when the run has ended (see "Soundness") |
| calls of a script function through an upvalue or a global, as an expression or a statement | itself, mutual recursion, other kernels |
| `t[k]`, a read of a table element | `t` a parameter, an upvalue, a global or a live local of a loop that holds a table, `k` an integer: the array part (see "Table elements in the C tier") |
| `#t`, the length of a table | of a table without a metatable |
| `t[k] = v`, a store of a table element | `k` an integer, `v` a number: any key, also an append (see "Table stores in the C tier") |
| `x ?? y` (docs/notes/luajit.md) | `x`: a number or a boolean is never nil. `f() ?? y` with `f` returning nothing is the call, then `y` |
| calls of the math library functions listed in "Native calls" | `math.floor(x)`, `local floor = math.floor ... floor(x)`: run as operations, not as calls |

and nothing else: no tables but for those reads and stores (no field, no constructor), no strings, closures, varargs, assignments to globals or fields, native functions without a tier
signature (but for the math library functions that are run as operations; see "Native calls"), method calls, function values used as values (as arguments, say), several results. A function with any of
those simply stays interpreted. (A loop that is taken over in the middle of a call may also call a function that a local of the
running function holds, and read and assign the locals that closures capture: see "Loops".)

The lowering does not read the specialized state of the arithmetic and comparison nodes (`ArithII`, `ArithNN`, `CmpFF` ...):
they record that a node saw only integers, or numbers, but not which numbers an `ArithNN` met, and a node that was never
evaluated has not specialized at all. It recomputes the types from the operands with the rules the specialized nodes encode
(integer op integer is an integer for `+ - * // %`, anything with a float is a float, `/` and `^` are floats, a comparison is a
boolean): the types of the parameters come from the arguments of the call, constants and the results of calls follow. A
variable, parameter or result that gets an integer in one place and a float in another (`local s = 0 ... s = s + 0.5`) is a
**number of either kind** (`n` in `tier_state`, as in `compiled if->n`): the generated code keeps it as an `nfcr_N`, the value
and a 32-bit flag that says which, and its operators (`nfcr_nadd`, `nfcr_nlt` ...) do what the interpreter's do on two numbers: an
integer with an integer gives an integer (wrapping), anything with a float a float, so `s` is the integer `0` for as long as the
loop has not run and the result of the function has the kind the run gave it (`acc(0, 0.5)` is `0`, `acc(4, 0.5)` is `2.0`). An
arithmetic operation on one of these and an integer is one again, on one and a float a float. A function is refused when the
result depends on the values in a way that does not fit that: a boolean and a number in one variable or result, a path that
returns a value and another that falls off the end, a bitwise operation on a float that is one for certain, an order comparison of
booleans, a `for` loop whose start or step is a number of either kind (it counts in integers or in floats depending on them; its
limit may be one).

### Soundness

The compiled code has **no side effects** of its own: it reads its arguments and the values of the upvalues and globals it uses,
and returns a number, a boolean or nothing. It needs no safe point, and calls nothing that is not a kernel,
except natives that declare a tier signature, whose effects are recorded and replayed (see "Native calls" below). The one exception
are stores into tables, which are logged and undone when a run is abandoned ("Table stores in the C tier").
That is what lets every assumption that fails be handled by *abandoning the run and doing the whole call again in the
interpreter*, with nothing to undo:

- **Entry guards**, checked by the engine before every run: the argument tags are those of the version; for every function the
  code calls, the upvalue or global that names it holds a closure of the function that was compiled (checked by identity of
  the function, not of the closure, so the closures of one function made by a factory work, each with its own upvalues);
  every upvalue and global it reads has the type it had; the recursion fits under `State::max_depth` and the value stack. The
  values of the free variables are collected at the same time. Nothing runs between the check and the end of the run, so the
  answer holds for the whole run. A guard that fails is `tier_guard_misses`; the call is interpreted.
- **A run that fails half way**: an integer `//` or `%` by zero (also two numbers of either kind that turn out to be integers),
  a bitwise operation on a float without an integer value, a `for` loop with a step of zero, a recursion that reaches
  `State::max_depth` (these are the places where the generated code calls `nfct_bail`) jumps back to the entry with a
  `longjmp`, which costs nothing on the way in, and the engine redoes the call in the interpreter. That finds the same error
  with its message, its position and its traceback (or, for a recursion that was too deep, the `stack overflow`), and, for a
  call that was only abandoned, the same result. `tier_aborts` counts them. A version that aborts in more than a quarter of its
  runs, after eight aborts, is given up.
- **The same arithmetic**: the integer and float operators, the shifts, the comparison of an integer with a float and the
  arithmetic of a numeric `for` loop are in `nfcast_tier_rt.h`, which the interpreter includes and the generated code pastes
  into its source; the interpreter's own copies were removed. `pow` is called through a pointer the C compiler cannot see through,
  so that it does not fold `pow(2.0, 0.5)` with its own correctly rounded result where the interpreter calls the library.
- **The order of evaluation**: C leaves the order of operands open; a program in which the first of two operands raises an
  error and the second loops for ever must still fail, so an operand with a call or a division in it that is followed by another
  such operand goes into a temporary first.
- **Depth**: the compiled calls count like `State::depth`, with the same limit (`stack overflow` comes from the interpreter
  after the abandoned run), and the code is not run at all when the interpreter's value stack could not hold that many frames of
  the unit. A tail call does not count, as in the interpreter (`call_closure` reuses the frame of `return f(...)`), so a self
  tail call is compiled as a jump: the arguments go into temporaries first (they read the parameters that are about to change),
  the parameters take them, and the body starts again after the depth was counted. A tail call of another instance of the unit with the
  same result type (another function, or the same one with other argument types) is a **jump through the context**: the arguments go
  into `cx->targ` as words, `cx->tgt` names the callee, the depth is given back and the function returns. The wrapper `nfct_cN` that made
  the call which entered the chain runs the callee (`nfct_dR` switches on the index), and so on until a function returns normally, so
  the C stack stays flat and the depth is the one of the entry (the callee counts its own entry, as the interpreter's frame reuse does).
  A unit with such jumps calls every instance through its wrapper; a unit without them calls the instances directly (`#define`). A tail
  call with another result type is an ordinary call. Only a tail call written `return f(...)` is one: `return (f(...))` is a
  call that counts (the view of the tier keeps the two apart, `TierView::tail`, as `ReturnNode` does).

- **Assigned upvalues are copied in and out.** A kernel may assign an upvalue that holds a number or a boolean. The generated code
  works on a copy of it (the free variables are two words each in the array the engine fills at entry: the value, and for a number
  of either kind its kind), later reads in the same run, also in the other functions of the unit, see the copy, and the engine
  writes the copies back to the upvalues when the run has ended without being abandoned. A run that is abandoned wrote nothing,
  and the interpreter then makes the same assignments one by one up to the same error. That is only right while no other way into
  the same variable is used during the run, so the entry guard also checks, for every cell the unit reaches and assigns, that it is
  reached in exactly one place (two upvalues of two functions of the unit that are one variable, or the captured local of a loop's
  frame that a function of the unit has as an upvalue, are a guard that fails, `tier_guard_misses`; the call is interpreted). An
  upvalue that is assigned has the type it has at entry, widened to "a number of either kind" if the code assigns the other kind of
  number to it (`n = n + 0.5` on an integer); an assignment of a boolean to a number, or of a number to a boolean, is not compiled.

What the tier does not promise: timings; *when* the collector runs (compiled code has no safe points, so a program that watches
`collectgarbage("count")` sees other numbers); and the **sign of a NaN**, which `print` shows (`nan` or `-nan`). The interpreter's
operations make the processor's NaN; the front end folds `0.0 / 0.0` to a positive one, so an operation on two literals goes
through a call the compilers cannot see through (checked in `tier.cpp`), but nothing else was done about a C compiler that folds
a NaN-making operation it can follow through locals (not seen with gcc here). On a target where the C compiler fuses a multiplication
and an addition (aarch64, `__aarch64__` / `__FP_FAST_FMA`) the last bit of a float result could differ, and the tier does not compile
float kernels there: that code is untested, there is no such host in the tests. What can be checked without one is below.

**The fused multiply-add guard (`nfcast_tier.cpp`), checked without an aarch64 host.** Here there is no aarch64 gcc and no qemu;
clang 18 targets aarch64 and writes its assembly. The sample is the generated C of `kone(a,b,c) = ((a) * (b)) + (c)` (from
`nfcxx --emit-c`), with the product in a local in a second function, through each back end:
- **QBE** (cproc, then the QBE IL, then `qbe -t arm64` or `-t amd64_sysv`): never fused. cproc emits no fused operation, and QBE's
  arm64 and amd64 code generators contain none (the sources have no `fmadd`/`fmsub`); the aarch64 output is `fmul` then `fadd`.
- **gcc** (`gcc -O2 -fwrapv -fno-strict-aliasing`, which is what the gcc back end runs, with no `-std`, so GNU mode and
  `-ffp-contract=fast`): fused when the target has the instruction, which aarch64 always does. The middle end fuses across
  statements too. Checked on x86 with `-mfma` as a stand-in (the same middle-end decision): GNU mode gives `vfmadd132sd` and
  `vfmsub132sd` for all three shapes; `-std=gnu17 -ffp-contract=off` and `-std=c11` give none; without `-mfma` (the driver never
  passes it) there is no fusion on x86.
- **clang** `--target=aarch64-linux-gnu -O2`: `fmadd` for the single expression, `fnmsub` for `a*b - c`, and the product in a local
  is not fused (clang's default is contraction within an expression). This is clang's behaviour, not gcc's.
- **The shared helpers do not prevent it.** Generated code writes `+ - * /` on doubles as C operators, and the interpreter's
  float `+ - * /` are its own `ar_nn` in `nfcast_nodes.cpp`. The `nfcr_*` helpers cover comparisons, `fmod`, `floor(a / b)`,
  `pow` and the arithmetic of a numeric `for`, not the four operators. The interpreter does one operation per node, with the
  operands reached through virtual `eval` calls, so no compiler can fuse across two of its nodes (a structural argument: the
  aarch64 object of `nfcast_nodes.cpp` could not be made, as there is no aarch64 sysroot).

Decision: the guard stays as it is. The QBE back end, which is the default, does not contract, so the refusal is stricter than
needed there; the gcc back end does, and nothing here can show the narrowed guard is right on aarch64. The `__FP_FAST_FMA` and
`__ARM_FEATURE_FMA` clauses test the flags of the tier's own build, not those of the generated code (no `-mfma` is passed to it),
so they are conservative. Follow-up when an aarch64 host exists: refuse only for the gcc back end (or give the gcc compile of
the generated code `-ffp-contract=off`, which would also change the C++ the gcc back end compiles), then run `tests/ast/run.sh`
there with the float cases.

### Native calls

A native function may declare what it takes and returns with `Native::tier_sig`, a string such as `"ii>f"`: one letter per
argument, `>`, one letter for the result. The letters are `i` (integer), `f` (float), `n` (a number of either kind), `b` (a boolean)
and, for the result only, `v` (nothing). A native without one (`nullptr`, the default) still makes a function ineligible. A call of a
native that has one, through an upvalue or a global, as an expression or a statement, with at most 12 arguments, is part of a kernel:
the arguments are checked against the letters (`n` takes an integer, a float or a number of either kind; any other mismatch makes the
function ineligible, `... to a native whose tier signature wants ...`), and the result has the type of its letter. The binding is an
entry guard like that of a called script function: the upvalue or global must hold a native with the same `tier_sig` (it may be
another native; it is called by what the binding holds at entry).

The contract a native accepts by declaring one: it returns exactly one value of its result letter (none for `v`), and it does not read
or assign the globals and upvalues of the calling script other than through its arguments. It may have any other effect (output,
host state, allocation) and may call script functions; it may raise an error.

Natives are the one thing a compiled run does that cannot be done twice. So every run of a unit that calls natives keeps a log: each
call, with the results it gave (pinned against the collector) or the error it raised. When the run ends normally the log is dropped.
When it is abandoned (any `nfct_bail`, a guard of a nested call, a result that does not fit the signature), the log goes to the front of
a replay queue (`TierState::replay`), and the interpreter, redoing the call from the start, takes the call of a native with a tier
signature from that queue instead of calling it (`tier_replay`, in `invoke_native`): the same results, the same error, in the same
order. A compiled run nested inside the redo (a kernel the interpreter calls again) takes its natives' calls from the queue too. So each
effect of a native happens once, whatever is abandoned:

- **A result that does not fit**: the native returned a float for `i`, or two values, or none for `f`. The run is abandoned; the redo
  gets the value the native really returned, and goes on with it as the interpreter would.
- **An error a native raises** in a compiled run abandons it; the redo raises the same error value at the same point. As it was
  created while the compiled code ran, its position and traceback are those of the frame that entered the compiled code, not the call
  site of the native (natives are called with no call site). C++ exceptions are kept as an `exception_ptr` and rethrown the same way.
- **Depth**: a native call where the recursion is at `State::max_depth` abandons the run without calling it; the redo calls it (or
  raises the depth error) as the interpreter would.
- A native may call script code, which may enter compiled code again; nested runs reuse the engine's buffers for arguments and free
  variables, so a run of a unit with natives works on its own copies, and commits the upvalues it assigned from them.

The generated code calls a native through `nfcr_Ctx::ncall` with its arguments as words (the value, then the kind: 0 integer, 1 float,
2 boolean) and gets the result back the same way; a non-zero answer means abandon. `tier_native_calls` counts the calls compiled code
made, `tier_replays` the calls answered from the queue.

**Math library functions as operations.** A call of one of these is not a native call in compiled code but the operation itself,
with no record and no call through the engine: `math.floor`, `math.ceil`, `math.min`, `math.max`, `math.abs`, `math.fmod`,
`math.tointeger`, `math.ult`, `math.sqrt`, `math.sin`, `math.cos`, `math.tan`, `math.asin`, `math.acos`, `math.atan` (one or two
arguments), `math.exp` and `math.log` (one argument). None of them has an effect or reads anything but its arguments, so a run that is
abandoned has nothing of theirs to undo. Which native a call names is `native_math_op` (`nfcast_lib.cpp`, a `MathOp`); the callee may be

- a constant, when the field was bound at load (`State::bind_globals`, `NFCAST_BIND=1`): nothing to check;
- an upvalue, a global, or (in a loop that is taken over) a local of the running function that holds the function when the unit is
  built (`local floor = math.floor`): the binding is an entry guard, checked like the binding of a called script function, and a
  binding that holds anything else is `tier_guard_misses` and an interpreted call;
- the field itself, `math.floor(x)`, read at every call in the interpreter: accepted once the field node has settled on reading a
  table (`FieldTab`, the only field class `tier_view` shows, as `K_FIELD`; a node that is still collecting feedback makes the function
  refused this time, and it is looked at again), and only as a callee, with a global as the table. The entry guard reads the global
  and the field again (a field that is there is read raw, so a metatable does not matter). A field read as a value (`math.pi`
  without the binding) is still refused.

The results are the interpreter's, the kinds included (`tests/ast/cases/tier_math.lua` against a real Lua 5.4, `tests/ast/tier.cpp`):

| Function | In compiled code |
| --- | --- |
| `floor`, `ceil` | an integer stays; a float gives the integer, and a float whose floor is not an integer (beyond 2^63, an infinity, a nan), where the interpreter gives a float, **abandons the run** |
| `tointeger` | an integer stays; a float with an integer value gives it; any other float (the interpreter gives nil) abandons the run |
| `min`, `max` | up to 12 arguments. The result is one of the arguments as it is: all integers give an integer, all floats a float, a mix a number of either kind (`n`). Two arguments that are not ordered keep the first (`v < best ? v : best`), so `min(nan, 1)` is nan, `min(1, nan)` is 1 and `min(0.0, -0.0)` is `0.0` |
| `abs` | keeps the kind; the most negative integer stays |
| `fmod` | two integers: C's remainder (the sign of the dividend), 0 for a divisor of -1, and a zero divisor abandons the run (the interpreter raises `bad argument #2 to 'fmod' (zero)`); otherwise C's `fmod` on doubles. Not lowered when an argument is a number of either kind |
| `ult` | two integers, compared unsigned; a boolean |
| `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `exp`, `log` | the libm function the interpreter calls, through a pointer the C compiler cannot see through (it would fold `sin(0.5)` with its own rounding); `sqrt` and `fabs` are exact and called directly |

A math function is a native call in the interpreter, and a native call at `State::max_depth` raises `stack overflow`. A compiled
function that has one of these operations therefore abandons its run when it is entered at the limit (one test after the depth is
counted; a loop that is taken over tests it once), and the interpreter raises the error where it finds it. The helpers
(`nfct_ffloor`, `nfct_imin`, the pointers to libm) are emitted into a unit only when it uses them, so the text of a unit without
them is what it was. In a count run (`NFCAST_TIER_COUNT`) a callee that is a global or a field is refused: the interpreter counts the
read of the global, which the operation does not make. Not lowered: `math.log` with a base, `math.modf` (two results),
`math.random` (it has state), and any function called with another number of arguments than the table says.

`math.min` and `math.max` themselves were changed to do what Lua 5.4's do: they compare their arguments with `<` (strings, and
values with `__lt`, included) and return the argument itself; before, they converted strings to numbers and refused everything
else with `number expected`. The fuzzer found it (`FUZZ_MATH=1 tests/ast/fuzz_tier.sh`: eight of thirty seeds differed from the
reference in an error message, with the tier off too).

### Table elements in the C tier

A kernel, or a loop that is taken over, may **read** elements of a table: `s = s + t[i]`, `a[i] * b[i]`, `local x = t[k]`. (The
stores are the next section.)

- **The table** is a value of type `t` (`Y_T`, the `Table*` as a word): a parameter (`compiled ti->n` in `tier_state`), a live
  local of the loop, an upvalue or a global. The entry guards are the ones there were: the argument, the local or the free
  variable holds a table. Nothing else can be done with one: it is not assigned (`local u = t` is refused), returned or
  compared; it may be passed to another kernel of the unit, which reads it.
- **The read** is compiled only from the node class a table read with integer keys has settled into (`IndexArr`, the JIT's rule:
  no feedback is skipped), with an integer key, or a number of either kind (a float with an integer value is that key, any other
  abandons the run). It is `nfct_idx` (emitted into a unit that uses it, with the offsets of
  `Table::arr` and `Table::asize` of this build, taken from a probe object as the JIT takes them; a build whose `Value` is not 16
  bytes with the tag first refuses the read): key `k` is `arr[k - 1]` for `1 <= k <= asize`, read again at every access, since a
  native the code calls may grow the table.
- **The value** is a number of either kind (`n`): the element's tag says whether it is an integer or a float, so one compiled
  function serves arrays of integers, of floats and of both, and `s + t[i]` with a float `s` is a float addition.
- **Everything else abandons the run**: a key outside the array part (the hash part, or nil), a hole, a boolean, a string or a
  table as the element. The interpreter then does what it does: the hash lookup, the metatable's `__index`, or the error with its
  message. A table with a metatable needs no test, because an element that is there is read raw by the interpreter too. A version
  or a loop that is abandoned in more than a quarter of its runs, after eight, is given up, as always.
- **The length** `#t` is `nfct_len`: `Table::length`, the size of the array part, or a border searched for in it when its last
  element is nil. A table with a metatable abandons the run (it may have a `__len`).
- **Not lowered**: fields, keys that are not numbers or are floats for certain, and a count run
  (`NFCAST_TIER_COUNT`: the interpreter counts the bytes of the read on its line).

`tests/ast/cases/tier_tables.lua` (against a real Lua 5.4, every configuration) and a section of `tests/ast/tier.cpp` check the
results, the abandoned runs and the guards.

### Table stores in the C tier

A kernel, or a loop that is taken over, may **store** a number at an integer key of a table: `t[i] = i`, `a[i] = a[i] * 2`,
`h[k] = h[k] + 1`, `t[#t + 1] = x`. An abandoned run is done again by the interpreter, so what it stored must be gone by then. The
scheme is an **undo log**, and for loops **checkpoints**.

- **The log.** Every store first puts four words into a log of the engine (`nfcr_Ctx::log`): the table, the key, and the element
  that was there. When the run is abandoned the engine puts the old elements back, the last store first, and the interpreter does the
  call or the loop again: it makes the same stores up to the same point, and the error, a metamethod or the odd value that
  stopped the compiled code finds the tables as it would have without a tier. Nothing else runs between the first store and the end of
  the undoing: compiled code has no safe point, a store runs no script code (a table with a metatable is not stored into), and
  a unit that both stores and calls a native function is refused. So nobody sees the stores of a run that is undone. A log needs no
  assumption about which tables are the same: it is a list of writes in their order, whoever reads them back.
- **A store** (`nfct_st`, `IlGen::store_elem`) is made in place when the table has no metatable, the log has room, and the key is in
  the array part, or is one past its end with room there and an empty hash part (an append). Otherwise the code calls the engine
  (`nfcr_Ctx::tset`, `store_call`): the store is then the interpreter's `Table::set_int`, which grows the array part or uses the hash
  part, and `tier_store_calls` counts it. That allocates, but never collects. There is no write barrier to keep: the collector marks
  everything in one go at a safe point. A metatable abandons the run (`__newindex`). What was in the element does not matter:
  numbers may be stored over strings or nils, and the log keeps the old value (no collection can free it meanwhile).
- **Undone to the letter.** An append is marked in the log (`kLogAppend`), and undoing it makes the array part one element shorter
  again. Else it would end in a nil, and `#t` of a table with holes, for which Lua leaves the border open, could differ from what
  the interpreter alone gives. An append that takes keys over from the hash part cannot be undone so, and a unit that takes a length
  leaves it to the interpreter.
- **Checkpoints.** A loop that was taken over looks at the log at the top of an iteration. Once it holds 512 stores
  (`TierOptions::store_ckpt`, `NFCAST_TIER_STORE_CKPT`) the loop puts its live locals and the state of its `for` into
  `nfcr_Ctx::ck`, the engine copies the free variables, and the log is emptied: these stores stay. A run that is abandoned later goes
  back to the last checkpoint and not to the takeover, and the interpreter goes on from there (`tier_loop` returns 3, as it does for
  the JIT). So the log of a long loop stays small, and at most some 512 stores are made twice. `tier_osr_resumes` counts these.
- **A kernel as a whole has no checkpoints**: the interpreter cannot go on in the middle of a call. Its log grows up to 262144 stores
  (`TierOptions::store_log`, `NFCAST_TIER_STORE_LOG`, 32 bytes each). A run that needs more is abandoned and the version is given up:
  the function stays interpreted and its loops are taken over instead, with checkpoints. The same holds for a loop one of whose
  iterations stores that much: the loops inside it are taken over.
- **Not lowered**: a value that is not a number for certain (nil, a boolean, a string, a table), a key that is not an integer or a
  number of either kind, a store that the interpreter has not run yet or that has seen other keys (only the node class
  `SetIndexArr` is lowered), stores together with native calls (the math library functions are operations and are fine), a count
  run, and a table made or assigned in the kernel.

**Numbers.** Wall seconds of `tests/ast/bench`, the Path B build of the driver, warm cache, best of three on a shared four-core
machine that was busy (the interpreter's column moved by a quarter between runs), before and after the stores and `#t` were lowered:

| program | interpreter | C tier before | C tier after | IL route before | IL route after |
| --- | --- | --- | --- | --- | --- |
| `stores` (fill, update in place, histogram, prefix sum, sieve) | 2.44 | 2.79 | 0.82 | 2.90 | 0.34 |
| `tables` | 1.41 | 0.41 | 0.33 | 0.31 | 0.15 |
| `append` | 0.44 | 0.39 | 0.16 | 0.48 | 0.12 |
| `ext` | 1.38 | 1.00 | 0.61 | 1.23 | 0.56 |

The default route is behind the IL route here because Path B does not inline the helpers that pass a number of either kind by value
(`nfct_idx`, `nfcr_nadd`, `nfcr_nmod` ...): in the histogram they and `nfct_st` are more than half of the instructions. With more units to
compile, a cold cache costs more on the default route (`stores`: 20 s for 20 units against 3 s for none).

Tests: `tests/ast/cases/tier_stores.lua` (against a real Lua 5.4), the section "table stores" of `tests/ast/tier.cpp` (what is undone
and how often, checkpoints after 1, 7 and 512 stores, a log that is too small, metatables), and `FUZZ_STORES=1 tests/ast/fuzz_tier.sh`.

### Loops: on-stack replacement

A function that is called once and runs a hot loop is not helped by compiling the function: the call is over before the code is
there. The loops of the main chunk, which is a vararg function and is never a kernel, are the same case. So a loop (`while`,
`repeat` or numeric `for`) is also compiled by itself. Every loop node has a counter of its iterations (`TierOptions::loop_threshold`,
50000; separate from the counter of the function it is in). When it is reached, the loop is lowered like a kernel with the same
rules for its body, as the first function of a unit, and built (the same cache, the same driver, `Sync` or `Async`). Compiled
code takes the loop over **at the top of an iteration**: after one has ended, or, once the loop is compiled, at the entry of the
loop (a function called again, an inner loop run again). Nothing is needed of the part of the function outside the loop.

- **What is handed over.** The locals the loop reads or assigns and does not declare (found while the loop is lowered, at most 24) go
  in by value, with the types they have in the frame at that moment (a version per combination of types, up to four per loop). Their
  values come back, with the kinds they ended with, when the loop has ended, and are stored in the frame; the other locals of the
  function, and the ones the loop declares, are not touched. A local that a closure captures (it lives in a cell) is handed over
  through its cell. A `return` from the loop writes them back too, before the function returns: a closure that outlives the call may
  hold the cell of one. The state of a `for` loop is passed too: the next value of the variable and the count of the integer loop, or the
  variable, the limit and the step of the float loop; the header of the `for` (which has run) is not lowered, so it may be anything,
  `#t` or a call of a native function. The test of a `while` is the first thing the compiled loop runs, and a `repeat` starts at its
  body.
- **What it may contain.** What a kernel may, and a `return` of a number or a boolean (or of nothing) from the function the loop is in.
  Of a named vararg `...args` of that function: `args.n` and `args[k]` with a constant integer `k`. They are free variables of the
  loop like an upvalue (`FreeVar` kinds 3 and 4): read from the frame at every takeover, with the kind they had when the loop was
  compiled as the guard (a nil, past the end, is never compiled).
  A callee may also be a local of the running function (`local function sq`), checked like an upvalue or a global at every entry.
- **Soundness.** As for a kernel: the compiled loop has no side effects until it ends (it works on copies of the locals and of the
  assigned upvalues), so whatever it assumed and finds untrue is handled by abandoning the run, and **the interpreter goes on from the
  same point**: the state at the top of the iteration that was handed over, with nothing changed, which is the state the interpreter
  was in. Errors, their messages, positions and tracebacks are the interpreter's, because it is the interpreter that finds them. The
  price of that is that the work of an abandoned run is done again; a loop that is abandoned is not tried again before it is entered
  anew, and one that is abandoned in more than a quarter of its runs, after eight, is given up. The entry guards (the callees, the types
  of the free variables, the types of the locals, the depth and the stack, and the cells) are checked at every takeover.
  A loop that stores into tables goes back to its last checkpoint instead ("Table stores in the C tier").
  A loop that was not lowerable is looked at again at three growing gaps, then left alone for good.
- **What is not covered.** Loops whose bodies are not kernels (a store of something that is not a number, a string, a closure, a native call without a signature, a global write); a
  `for ... in` loop (`pairs`, `ipairs`, any iterator: nothing is compiled for them, and a `pairs` loop's body that calls such loops
  is ordinary interpreted code around a compiled inner loop); a live local that is nil, a table, a string or a function at the time
  (a table is fine when the loop only reads and stores its elements or takes its length; a loop is not compiled for locals declared without a value, e.g. `local last` assigned in the loop); goto; more than 24 live
  locals; a loop inside an inlined body. A loop taken over from the middle is taken over only at the top of an iteration, not
  inside the body of an iteration.

### Compiling

`request` builds the unit: the function and the kernels it calls, found through the bindings at that moment; types them for the
argument types of the call (one instance per combination of argument types, found by iterating to a fixed point, which is also
how a recursion gets its result type); writes C++ with one `static` function per instance on unboxed `long long`, `double` and `nfcr_N` and an entry point `nfcast_tier_run(ctx, args, result)`; pastes `nfcast_tier_rt.h` in front; and hashes the text with the
driver's path and `NFCXX_BACKEND`. If `<cache>/nfcast-tier-<hash>.so` exists it is loaded (`tier_cache_hits`, no process runs: a
second `State`, or a second run of the program, compiles nothing); if not, `nfcxx -shared` makes it (`tier_compiles`; about 0.2 s for a
small unit on either back end when this was written, 0.7 s on Path B when "In process through pathb-jit" was first measured) and it is installed with a rename, so that another process building the same code
never sees half a file. The source stays next to it as `.cpp`. The cache directory is created with mode 0700 and refused unless
the user owns it and nobody else can write to it, because the shared objects in it are executed (nfceval's rule; the cache is
never cleaned). Nothing generated depends on addresses or on the State: the text of a program's kernels is the same on every run.

The generated code includes only `<setjmp.h>` and declares the three libm functions it needs itself, which makes it compile twice
as fast as with `<math.h>` (0.22 s against 0.45 s on gcc, 0.24 s against 0.54 s on qbe, best of five, for the unit of `fib`).

`Sync`: the call that makes a function hot waits for the compile and then runs the new code. `Async`: the engine starts the
driver as a **child process** and goes on; the calls it serves afterwards look at the process now and then, and a call after it
has ended picks the code up. At most `TierOptions::jobs` (2) run at once, the others wait. There is no compile thread, and the
reason was not taste: EDG's exception runtime kept one global stack of try blocks (`lib_src/throw.c` of the front end; the
interpreter pushes on it all the time, to run destructors when a script error unwinds), so a second thread running C++ code with
destructors while the engine ran would have corrupted it. On Linux that state is thread-local now (docs/notes/eh-shim.md, "Limits");
a compile thread would be possible there, macOS still has the global. A State that is destroyed with compiles running kills them. A failed compile
(no driver, the driver exits non-zero, a timeout, a bad `dlopen`) is `tier_failed` and nothing else: the function stays
interpreted.

### In process through pathb-jit

An opt-in second route, `TierOptions::route = TierOptions::Jit` (or `NFCAST_TIER_JIT=pathb` in the environment, which makes it
the default of a `TierOptions`; the name follows nfceval's `NFCEVAL_JIT=pathb`, `eval.md`): the generated C++ still goes through
the front end to Path B's IL in a child process, but the IL is compiled in the host by `tools/pathb-jit` (`pathb-jit.md`), which
is Path B's own code generator and assembler: no linker, no shared object, no `dlopen`. The default stays `nfcxx -shared`.
The route was first made for qbemir (MIR), which pathb-jit replaced; `NFCAST_TIER_JIT=qbemir` still selects it.

**Where the time of a compile was** when the route was made (the toolchain has changed since: the default route's `fib` was 661 to
681 ms then and is 382 to 387 ms now). One `nfcxx -shared` of a generated unit, Path B (a preload in every Ruby process of the
driver that logs its start and end; 4 cores that other jobs were using), for the unit of `fib` (one function, 14 KB of C++, of which
12 KB are `nfcast_tier_rt.h`) and for a unit at the limit of 24 functions (37 KB, each function a call, a `for` and a `while` loop
on floats):

| stage (ms) | `fib` | 24 functions |
| --- | --- | --- |
| the driver before the compile: Ruby with RubyGems (50), the plan, eleven helper processes, the host probes (`g++ --version`, `g++ -E -v`, each twice) | 410 | 410 |
| `pathb-cc.rb` itself (its start, `uname`, the `timeout` wrappers) | 90 | 90 |
| the front end, `pathb-dump.rb`: EDG's `cpfe` (16 to 50 under `strace`) and two more `g++` probes | 53 | 61 |
| Path B's IR passes (`pathb-ir-flat.rb`, the inliner above all) | 33 | 441 |
| the IL and the code: `pathb-ssa-build`, the code generator, the assembler (the last two: 15) | 32 | 361 |
| the link: `pathb-ldrt.rb`, `gcc-cc.rb`, `cc -shared`, `ld` | 100 | 100 |
| the whole compile | 728 | 1471 |

So the front end is under 7% of a compile, and what an in-process back end replaces (code generator, assembler, link) was 115 ms.
More than half of a small compile was the driver getting to the compiler. The route therefore does two things:

1. **The code is made in process.** The child writes the unit's IL (`NFCXX_PATHB_IL=1`, as for nfceval), which is kept in the cache
   as `nfcast-tier-<hash>.ssa` (the key says `route:jit`; the IL is Path B's whatever `NFCXX_BACKEND` is, and a gcc-built host
   runs it too); the host reads it, and `pathb_jit_add_il`, `pathb_jit_link` and `pathb_jit_sym("nfcast_tier_run")` give the entry
   point: 0.6 to 0.8 ms for the unit of `fib`. pathb-jit's code cache is `<cache>/jit`, so a second process reads the IL and takes
   the machine code from there: 0.1 ms, and 0.4 ms for the whole load, against 0.1 ms for the `dlopen` of a shared object.
2. **The child is Path B's compiler, not the driver** (`TierOptions::direct`, default on; `NFCAST_TIER_DIRECT=0` for the driver):
   `scripts/pathb-cc.rb` next to the driver, when it is there, started as the driver starts it (Ruby without RubyGems, with the
   driver's cache of compiled Ruby).

The child keeps Path B's IR passes. With qbemir it ran with `--ir-opt=none`, because MIR inlined the small functions of
`nfcast_tier_rt.h` itself; `tools/pathb-cg` inlines nothing, and without the passes those functions stay calls. Measured on
`tests/ast/bench_tier.sh` (Path B, seconds, cache warm, best of three; default route, this route with the passes, without):
`accum` 0.06, 0.07, 0.20; `intloop` 0.04, 0.04, 0.16; `osr` 0.11, 0.11, 0.30; `mathfn` 0.17, 0.17, 0.22; `tables` 0.38, 0.38,
0.47. With the passes the code is the default route's, as it is the same code generator's.

**Latency** (ms from the moment the build is asked for to the code being installed and callable, the figure
`NFCAST_TIER_DEBUG=1` prints; Path B host, `Sync`, three runs, the unit of `fib`): 382 to 387 on the default route, 154 to 165 on
this one; warm 0.1 and 0.4. Whole runs with the cache empty (`tests/ast/bench_tier.sh`, seconds, default route and this one):
`fib` 0.53 and 0.19, `accum` 1.05 and 0.44, `integrate` 1.07 and 0.37, `mandel` 1.54 and 0.50, `mathfn` 2.24 and 0.83, `osr` 1.63
and 0.57, `tables` 4.04 and 1.70.

**What the route leaves to the shared-object route**, each counted in `tier_jit_fallbacks` (the unit is then built by `nfcxx
-shared` as before, so the mode never loses a unit):
- no pathb-jit: `libpathb-jit.so` is not built or not found (`TierOptions::jit_lib`, `$NFCAST_TIER_JIT_LIB`, `$NFCEVAL_JIT_LIB`,
  `build/pathb-jit/libpathb-jit.so` next to the driver or in the checkout, `libpathb-jit.so` on the loader's path; it is loaded at
  the first compile, `RTLD_LOCAL`, as nfceval loads it, and a host that never asks for the route never loads it);
- a profile build (`TierOptions::profile`): it is the gcc back end's and links the profiler runtime (not counted as a fallback: the
  route is not tried). A count build (`NFCAST_TIER_COUNT`) is taken: its counters are plain stores through the context;
- IL that pathb-jit refuses, a unit Path B refuses (its status 3, or an object where the IL should be), and a child that fails.
For the refusals that are of the unit and not of the run, a file `nfcast-tier-<hash>.noil` next to the cache entry says why, and
the next process goes to the shared object at once (the file stays until the cache directory is cleared).
The two things the tier did for qbemir are gone: the volatile loads of `nfct_pow_p` and `nfct_opq_p` are IL that pathb-jit reads
as it is, and a unit with a function that never returns compiles as any other (MIR's inliner crashed on one).

`TierOptions::upgrade` (`NFCAST_TIER_UPGRADE=1`) is from the time when the in-process code was MIR's and slower on loops: once
the route's code is installed, the unit's shared object is built in the background and the calls after it has been loaded run it
(`tier_jit_upgrades`). The code is now the same either way, so it only costs the second build; it is kept and tested, off by default.

Otherwise the route is the tier as it was: the versions, the guards, `tier_state`, the on-stack replacement of loops, the JIT's
tier-up to this tier and the count builds do not know which route made the code. In `Async` mode the child writes the IL and the
call that finds it ended compiles it, in the engine's thread. A version that goes away frees its context (`pathb_jit_fini`,
`pathb_jit_free`), as it closes a shared object. `tests/ast/tier_jit.sh` (run by `tests/ast/run.sh` for its Path B build, skipped
without `libpathb-jit.so`) runs the tier's cases on the route, and `NFCAST_TIER_JIT=pathb tests/ast/run.sh` runs the whole suite
on it; `tests/ast/tier.cpp` has the checks through the API.

What would cut the rest: the child is still some 150 ms for a small unit, nearly all of it Ruby processes and compiler probes.
None of that is needed for a numeric kernel: the lowered form the tier types (integers, floats, numbers of either kind) could be
written as IL directly, with the operators of `nfcast_tier_rt.h` compiled to IL once (and inlined by a pass of the tier's own),
and then a compile is the millisecond pathb-jit takes and no process starts at all. The next section is that route (with the
operators written in place and not inlined from the header's IL).

### The IL written by the tier

A third route, also opt-in: `TierOptions::route = TierOptions::Il` (`NFCAST_TIER_JIT=il`): the tier writes the unit's IL itself, from the typed lowered form, and pathb-jit compiles it in the host. No C++ is written, no
front end runs and no process is started: a host with this route and `libpathb-jit.so` needs no compiler on the machine.

**The writer** is `IlGen` (`lib/ast/nfcast_tier_il.hpp`, a part of `nfcast_tier.cpp`), a second writer of the lowered form next
to `Gen`, which writes the C++. They take the same `Unit` and the same typing (`Infer`), and the code has the same interface:
`nfcast_tier_run(cx, args, result)`, the context's fields, the depth count, the words of the free variables and of the results,
the wrappers and the dispatch of tail jumps, the loop that is taken over with its three words of `for` state. So the versions, the
guards, the replay of natives and the on-stack replacement do not know which writer made the code.

**The operators of `nfcast_tier_rt.h` are written in place.** The other choice was to compile the header to IL once and inline its
functions with a pass of the tier's own: that needs the header's IL made at build time (by Path B, which a gcc-built host does not
have), a parser of IL and an inliner in the tier, and it would inline what Path B's passes leave of C++ written for another
purpose. Written in place, an operation is a few lines of `IlGen` next to the name of the function it is the IL of (`nfcr_idiv`,
`nfcr_imod`, `nfcr_shl`, `nfcr_f2i`, `nfcr_lt`, ...), and the writer knows what the C++ compiler has to find out: an integer
addition is one `add`, a division by a constant that is not zero has no test, a number of either kind (an `nfcr_N`) is two
temporaries, its bits and its flag, and a function that returns one returns the bits and leaves the flag in the context. The one
thing that stays a function is the rare half of a comparison of an integer with a float (an integer beyond 2^53), written into
the unit when it is used. The libm functions (`floor`, `fmod`, `pow`, `sin`, ...), `longjmp` and `_setjmp` are calls that pathb-jit
resolves in the host. The two writers must change together; `tests/ast/cases/tier_edges.lua` is the check that they agree, on
every operator over the edge values of both kinds, in every typing.

The IL is not in SSA form: a variable of the lowered form is one temporary with as many definitions as it has assignments, and
`tools/pathb-cg` makes the SSA form. For the unit of `fib` it is 63 lines (1.2 KB), against 110 lines (2.3 KB) of Path B's IL
for the same unit's C++: Path B's has the checks of the stores into the result (`pathb_check`) and the escapes of the frame's
slots, the tier's has copies that the code generator removes.

**What is covered**: everything `Gen` writes, so every unit the tier makes. Integers, floats, booleans and numbers of either kind;
the arithmetic, bitwise and comparison operators with the errors that abandon a run; `and`, `or`, `not` and the conditional
expression; locals, upvalues and globals that are read, and those that are assigned and written back; `if`, `while`, `repeat`,
numeric `for` with integer, float and mixed bounds (the overflow and step rules of `forprep`), `break`, `goto`; calls of
other instances, of the function itself and tail calls as jumps; natives with a tier signature and their replay; the math
functions that are operations; reads of table elements; loops taken over, with their results; count builds (`NFCAST_TIER_COUNT`).

**What falls back**, each unit counted in `tier_il_fallbacks` and then offered to the pathb-jit route (and by that one to the
shared object), so the mode never loses a unit:
- no pathb-jit (the library is not built or not found), or IL that pathb-jit refuses;
- a host that is not a 64-bit one with 8-byte `long` and `double` (the layout of `nfcr_Ctx` is written into the IL as offsets);
- units past `TierOptions::il_max` (`NFCAST_TIER_IL_MAX=n`; unlimited by default): the switch for the tests of the way back and
  for finding a unit whose IL is wrong, by halving;
- a profile build (`TierOptions::profile`) never comes here (not counted): it is the gcc back end's.
On the tier's cases (`tier_kernels`, `tier_osr`, `tier_math`, `tier_tables`, `tier_edges`: 128, 105, 54, 15 and 68 units) and on
600 seeds of `tests/ast/fuzz_tier.sh` (6874 units, half of the seeds with `FUZZ_MATH=1`) no unit fell back.

**The caches.** The IL is not kept: writing it takes some 20 µs, less than reading a file. pathb-jit's code cache
(`<cache>/jit`) is used as on the pathb-jit route, and a unit whose machine code comes from it counts in `tier_cache_hits`; one
that is compiled counts in `tier_compiles`, though nothing was started. The tier's sharing by Merkle hash (`TierOptions::share`)
does not apply: it saves compiles, and there is no compile to save. With `NFCAST_TIER_DEBUG=1` the IL of every unit is left in
the tier's cache as `nfcast-tier-<hash>.il.ssa`, and `PATHB_JIT_DUMP=1` prints the assembly.

**In `Async` mode** there is nothing to do in the background: the unit is compiled in the engine's thread by the call that asked
for it, which takes less than the `fork` of the other routes.

**Latency** (ms from the moment the build is asked for to the code being callable, as above; Path B host, `Sync`, four cores that
other jobs were using, which is why the other routes are slower here than in the figures above). The unit of `fib`, three runs
each: 1.0 to 1.4 on this route (0.6 of them in pathb-jit, the rest the load of the library and writing the IL for
`NFCAST_TIER_DEBUG`), 203 to 237 on the pathb-jit route. The 128 units of `tests/ast/cases/tier_kernels.lua`, cache empty: 44 ms
in all on this route (0.35 a unit, 1.0 the slowest), 23.4 s on the pathb-jit route (183 a unit) and 91.5 s on the default one (715
a unit). From the caches: 0.13 a unit here (the IL is written again and the code comes from pathb-jit's cache), 0.08 and 0.06 on
the two others. With pathb-jit's cache off a unit took 0.18, so the cache is kept, but it is no longer what makes a second run
fast.

**Whole runs** (`tests/ast/bench`, wall seconds, the Path B build of the driver, every function and loop compiled at its first
call or iteration; "cold" is one run with an empty cache, "warm" the best of three after it; the same loaded machine, so the
figures are good to about 20%):

| program | interpreter | default route, cold | warm | pathb-jit route, cold | warm | this route, cold | warm |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `accum` | 0.94 | 1.41 | 0.066 | 0.47 | 0.065 | 0.065 | 0.063 |
| `fib` | 0.40 | 0.60 | 0.023 | 0.19 | 0.022 | 0.026 | 0.023 |
| `integrate` | 1.47 | 1.58 | 0.038 | 0.53 | 0.041 | 0.041 | 0.036 |
| `intloop` | 1.53 | 1.71 | 0.057 | 0.52 | 0.058 | 0.051 | 0.042 |
| `mandel` | 0.33 | 2.63 | 0.012 | 0.84 | 0.015 | 0.015 | 0.010 |
| `mathbind` | 3.50 | 3.74 | 0.192 | 1.32 | 0.225 | 0.172 | 0.163 |
| `mathfn` | 3.53 | 3.22 | 0.199 | 1.13 | 0.200 | 0.142 | 0.142 |
| `osr` | 2.69 | 2.16 | 0.125 | 0.74 | 0.132 | 0.118 | 0.111 |
| `tables` | 1.42 | 5.29 | 0.437 | 2.11 | 0.447 | 0.290 | 0.238 |

So a cold run is a warm run: the compile no longer shows. The code is as fast as the C++ routes' where the C++ compiled to the
same instructions, and faster in `mathfn`, `mathbind` and `tables` (0.13 against 0.17, and 0.21 against 0.38, on a quiet
machine), where Path B's passes leave calls in the loops that the writer writes in place (the read of an element, `nfct_idx`, in `tables`;
`nfcr_imod` and `nfcr_f2i` in `mathfn`; the units of `tables` are 1683 lines of IL here and 5011 from the C++). One thing was slower
at first and is the rule for the writer: `intloop` (`s + i * 3 % 7`) took 0.055 s against 0.038 s, because the floored modulo
was written without a branch (the remainder, two comparisons, a mask and an addition) where the C++ has an `if` that is hardly
ever taken; `PATHB_JIT_DUMP=1` showed eleven instructions in the loop for it. Written as the two jumps it is 0.040 s. The same
was done for the floored division.

`tests/ast/tier_il.sh` (run by `tests/ast/run.sh` for its Path B build, skipped without `libpathb-jit.so`) runs the tier's cases
on the route with a driver that does not exist, and the ways back with the real one; `NFCAST_TIER_JIT=il tests/ast/run.sh` runs
the whole suite on it and `NFCAST_TIER_JIT=il tests/ast/fuzz_tier.sh` the fuzzer, whose summary then says how many units were
written as IL; `tests/ast/tier.cpp` has the checks through the API.

### Counters

`State::stats` gets: `tier_compiled` (versions that became callable: compiled or loaded), `tier_compiles` (driver runs),
`tier_cache_hits`, `tier_ineligible`, `tier_failed`, `tier_calls` (calls that ran as native code; a recursion inside one run is one
call), `tier_bailouts` (calls of a function that has compiled code that nevertheless ran in the interpreter), of which
`tier_guard_misses` (an argument or a binding the code did not assume) and `tier_aborts` (a run abandoned half way). `tier_native_calls`
(natives with a tier signature that compiled code called) and `tier_replays` (native calls answered from the record of an
abandoned run, see "Native calls"). For loops:
`tier_osr_runs` (loops, or what remained of them, that native code ran to the end or to a `return`), `tier_osr_bailouts` (times a loop
that has compiled code went on in the interpreter: a guard failed or a run was abandoned) and `tier_osr_ineligible` (loops that
cannot be compiled, counted once). `TierOptions::osr` (default true; `NFCAST_TIER_OSR=0`) turns the loops off;
`State::tier_loops(fn)` says what became of the loops of a function (`line 3: compiled ii; line 9: ineligible: why`).
The shared counters (`tier_compiled`, `tier_compiles`, `tier_cache_hits`, `tier_failed`) count the versions of loops too.
Table stores add `tier_store_calls` (stores made through `Table::set_int`), `tier_store_undone` (stores of abandoned runs that were
undone) and `tier_osr_resumes` (abandoned loops that went on from a checkpoint).
The pathb-jit route ("In process through pathb-jit") adds `tier_jit` (versions whose code pathb-jit made or loaded in the process),
`tier_jit_fallbacks` (versions it left to the shared-object route) and `tier_jit_upgrades` (versions that went on to their
shared object); `tier_compiles` then counts the runs of Path B's compiler as well as the driver's.
The IL route ("The IL written by the tier") adds `tier_il` (versions whose IL the tier wrote and pathb-jit compiled or loaded)
and `tier_il_fallbacks` (versions it left to the pathb-jit route, where they count again as `tier_jit` or `tier_jit_fallbacks`).

### Limits

- On-stack replacement takes a loop over only at the top of an iteration and only for the shapes above; the list of what it does
  not cover is in "Loops". A hot loop whose body stores something that is not a number into a table, or calls a native without a tier
  signature, still runs entirely in the interpreter unless the JIT takes it; reads of table elements and stores of numbers are
  compiled ("Table elements in the C tier", "Table stores in the C tier").
- A loop that stores and is abandoned after a checkpoint is the interpreter's until it is entered again: one odd element in a long
  loop costs the compiled code for the rest of that loop.
- Only the shapes above. In particular calls of native functions without a tier signature (but for the math library functions of
  "Native calls"), table fields and constructors, and function values stay interpreted.
- A math function that abandons the run (`math.floor` of a float beyond the integers, `math.tointeger` of a float with a fraction)
  costs the run and its redo, like any abandoned run; a kernel or loop that meets such values often is given up by the usual rule.
- Types are static: a variable is an integer, a float, a boolean or a number of either kind for the whole function; one that is a
  boolean and a number, or a function called with a string or a table, is not compiled. A number of either kind carries its flag and
  tests it in every operation, so it is slower than a plain `double`. At most four versions
  per function, 12 parameters, 24 functions in a unit, 48 typed instances.
- A toolchain finding, kept in `nfcast_tier_rt.h` as a comment: the QBE back end miscompiled a struct that has a 4-byte member next to
  padding and is copied by value, as the generated code copies an `nfcr_N`: the branch on the member tested the padding half of the
  word (a float came back as its integer part). It was found by comparing a small accumulator with real Lua. Root cause: amd64 isel
  of QBE (fixed by `the fork commit 'nfcxx patch: wflag'`, test `tests/cases/qbe_wflag_padding.cpp`, report `docs/notes/qbe-wflag.md`). With the
  patch `nfcr_N`'s flag is a 32-bit `int` again; with a QBE built without it, 4 checks of `tier.cpp` and `tier_kernels.lua` fail on
  qbe (`tools/pathb-cg` tests the word alone).
- A kernel that fails often costs the failed run plus the interpreter's run until it is given up.
- **A tail call between functions with results of different types is still a C call.** The jump above needs the callee to return the
  same type as the caller (`return g(x)` in `f` where `g` returns a float and `f` an integer is not one). Such a recursion deeper than
  `State::max_depth` (1500) abandons its run at the limit, and the interpreter goes on in constant stack; each tail call that the
  interpreter makes is offered to the compiled version again, which runs up to the limit and is abandoned, and a version that aborts in
  more than a quarter of its runs, after eight, is given up. A given-up version is then found by its argument types without building a
  signature (`try_versions` sets `given_up`); before that, every interpreted call of such a function built a signature vector and looked
  it up, which was about two thirds of the cost of the mutual recursion below (not a native cost: `tier_calls` stays at zero there).
- **Mutual tail recursion** (`is_even` / `is_odd` written as `return is_odd(n - 1)`, same result type) is a jump, and was measured as
  such (below). Before the change it was a C call per step: the native runs stopped at the depth limit, eight of them per version,
  and the interpreter paid for each attempt and for each signature lookup on the way.
- Entering native code from the interpreter costs about as much as a call of a small function in the interpreter (the checks, a
  `setjmp`): a tiny kernel called from a loop in the interpreter gains little (ten million calls of
  `x * 2 + 1`, 0.54 s instead of 0.53 s); what gains is a kernel with a loop or a recursion inside, which runs inside one entry.
- A `for` loop with a NaN start or limit does what Lua's `forprep` does (the body of a float loop runs once; `nfcr_forlimit` takes a
  NaN limit as Lua does), in the generated code as in the interpreter.
- It needs POSIX (`fork`, `dlopen`), the nfcxx driver and the `lib/ast` directory next to it at run time.
- A compile is a child process: 0.4 s for a small unit on the default route, most of it the driver and Path B's Ruby stages,
  not the front end or the back end ("In process through pathb-jit" has the timeline). The pathb-jit route brings that to
  0.15 s with the same code; a profile build still takes the default route.

### JIT: machine code for loops (integers, floats and table elements)

`TierOptions::jit` (off by default; the test driver takes `--jit`, with the tier on) takes a hot loop over with x86-64 machine
code instead of the C tier. It uses the same hook as the C tier's on-stack replacement (`tier_loop` in `nfcast_tier.cpp`, the same
takeover points at the top of an iteration, the same state handed over for a `for` loop), the same rule that an assumption checked at
entry that fails leaves the loop to the interpreter, and the same reason that is sound: what the code has done when it leaves is
what the interpreter would have done up to that point (its stores to tables are the interpreter's stores, and the locals are written
back). The code allocates only through the interpreter's own table stores and constructors, and gives the collector the
interpreter's safe points (see "Allocation and safe points", "Tables made in the loop"). A loop the JIT refuses goes on to the C tier as before, and with the JIT off nothing changes.

Files: `lib/ast/nfcast_jit.hpp` (the interface, the `jit::Code` of a loop) and `lib/ast/nfcast_jit.cpp` (the encoder, the walk over the
tier's view of the loop, and the mapping of the code). No dependency is added: `mmap` and `mprotect` from libc, the instructions' bytes from the assembler's
encoder (`tools/qbe-as/x86-encode.h`, a header; `docs/notes/pathb-qbe-as.md`).
The code is mapped read-write, filled, then made read and execute. `jit::available()` is true on x86-64 Linux only. On any other host
the JIT is off: every loop is refused with the reason "not available on this host", and nothing fails to build.

**The subset.** Only loops whose body is arithmetic on locals, integers and floats:

- loops: `while`; `repeat`; a numeric `for` (the loop that is taken over, and nested ones) whose step is a numeric constant that is not
  zero. The kind of the loop is the interpreter's (NumForNode): an integer loop when the start and the step are integers, a float loop
  otherwise. An integer loop takes a float limit as the interpreter clips it (`nfcr_forlimit`: a limit beyond the range, or a nan, runs
  as the interpreter's does, and a loop it does not run is skipped). A float loop converts its start, limit and step to doubles and runs
  with the interpreter's first test (`0 < step ? limit < idx : idx < limit` skips the body; a nan start or limit does not skip) and its
  test after each iteration (`0 < step ? idx <= limit : limit <= idx`). The loop variable of a float loop is a float. The loop that is
  taken over may be either kind; a loop node entered with the other kind than its code was compiled for is left to the interpreter (the
  kind is checked in `jit_take_over`). `break`.
- types: every local of the loop (and every hidden variable of a `for`) has one type for the whole loop, an integer or a float. The
  type of a live-in is the type of its value when the loop is compiled, and the entry guard checks it at every takeover. A local the
  loop declares takes the type of its value; an assignment that would give a local the other type is refused. A float is its IEEE
  double bit pattern in its word, and the operations on it are SSE2 (`addsd`, `subsd`, `mulsd`, `divsd`, `ucomisd`).
- values: integer and float constants; locals of the loop and the locals it reads or assigns from outside; `+`, `-`, `*` and unary `-`,
  which wrap as the interpreter's integers do, and the same on floats (the unary minus flips the sign bit: the interpreter's `-x`);
  `/` (always a float: both operands are converted to doubles and divided, so `1 / 0` is `inf`, `0 / 0` is `nan` and no error is raised,
  as the interpreter's `arith_numbers`); `^` (always a float: `flt_pow`, the interpreter's own function, see "The calls"); an integer
  operand of a float operation is converted to a double first, as the interpreter does. `//` and `%` on floats: `floor(x / y)` and
  `flt_mod` (the interpreter's own `fmod` with the sign of the divisor), no error for a zero divisor (`inf`, `nan`). `//` and `%` on
  integers, floor division and modulo with the sign of the divisor as the
  interpreter's helpers (`nfcr_idiv`, `nfcr_imod`) compute them, and a divisor of -1 as they do (`-a` and `0`, which wrap); the
  bitwise operators `&`, `|`, `~` (binary xor), `<<`, `>>` and unary `~` on integers. The shifts follow the interpreter's `nfcr_shl`:
  a count of 64 or more, or of -64 or less, gives 0, a negative count shifts the other way, both logically (the code tests the count
  and shifts with `shl`/`shr` by its absolute value, so no count is masked).
- conditions: `<`, `<=`, `>`, `>=`, `==`, `~=` between two integers, between two floats (`ucomisd`: a nan makes every
  comparison false except `~=`, as the interpreter's `<` and `==` do), or between an integer and a float. The last one is exact, as the
  interpreter's: the code calls the interpreter's own `nfcr_lt_if`, `nfcr_lt_fi`, `nfcr_le_if` and `nfcr_le_fi` (`nfcast_tier_rt.h`,
  which compare an integer beyond 2^53 with a float without rounding the integer) and `raw_equal` for `==` (see "The calls"); `>` and
  `>=` are the `<` and `<=` of the operands swapped, as the interpreter has them. `and`, `or`, `not`; `if` / `elseif` / `else`. A constant
  or a number as a condition is true or false as Lua says.
- the math library functions as operations (below, "Math functions"): `math.floor`, `ceil`, `min`, `max`, `abs`, `fmod`,
  `tointeger`, `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `exp`, `log`.
- the 3.0 syntax (docs/notes/luajit.md, "The tiers"): `x ?? y`; the hidden slot of a compound assignment to a computed key, which is
  declared where it is bound (a statement) and read as a local; `args.n` and `args[k]` of a named vararg, the second like a table
  element (`vararg_addr`: the frame is the first word of the run's context, `Frame::va` and `Frame::nva` at offsets taken from the
  interpreter's layout, as the table's are).
- statements: `local` with one value for each name, and assignment (also several at once), and the stores of table elements (below).
- table elements (below): `a[k]` in a condition, as a number in an expression, and `a[k] = v`.
- tables as values of locals: `local t = {x, y}`, `t = {}`, `local p = ps[i]`, `ps[i].x`, `g[i][j] = v` (below, "Tables made in
  the loop"); the fields `t.name` and `t.name = v` with a constant name (below, "Fields").


**Refused at compile time** (the loop is left to the interpreter or the C tier, and `jit_refused` counts it once): a bitwise operator on
a float, even one with an integer value (the interpreter raises "has no integer representation" for a float without one, and the code
does not encode that error); a local that takes the other type in an assignment (an integer in a float local, a float in an integer
one); a comparison or a logical operator used as a value; a call the subset does not cover (see "The calls to Lua functions"); an
upvalue or a global read as a value (a callee is read by its call); strings; a table as an argument of a call, in a comparison, as
a whole condition, or in an assignment of several values; a constructor among the items of another, or with a call, a computed key or
more than 16 items; a table element or a field read into a local after a call of the same statement, in the
loop's own condition or in a loop inside it (see "Table elements"); an element, a field or a length that is the right operand of an operation
whose left operand is a call (`f(i) + #t`: the code computes the right operand first, and the callee may change the table; such a
read of a length was compiled before, with the length from before the call); an element at a key that is not an integer expression, or of a table node that is
generic (one that has not settled is left to the interpreter: "Cold code"); a local captured by a closure; `return`; a numeric `for` whose step is not a numeric constant, or is
zero (the interpreter reports a zero step), and a table element in its start or limit; a local read before its declaration in the text
(a slot that an outer local shares). A loop whose layout check fails (`value_layout_ok`) is refused with that reason.

**Entry guard.** Every live-in local (one the loop reads or assigns and does not declare) must hold a value of its type in the frame at
every takeover: an integer, a float for a float local, or a table for a table the loop indexes (a live-in that is not a number or a table
when the loop is compiled is an integer local, as before, and the guard then refuses it). `jit_guard_misses` and `jit_bailouts` count a failure, the interpreter goes on, and the loop is not taken over again until it
is entered anew. A float local compiled as a float that is entered with an integer was such a failure, and so was an integer local
that holds a float: the entry now gets another version of the code (see "Versions"), and the guard fails only when no version can
be made (a string or a nil where a number was, a number where a table was, a count run). A float that the loop adds to an integer local (`s = s + f` with `f = 2.5` and `s = 0`) is no
longer a guard failure: the assignment would change the type of `s`, so the loop is refused at compile time.

**Deopt.** The code stops at an operation it cannot finish, and goes back to the interpreter for the unit that holds it. Two kinds of
operation do: a `//` or `%` by zero, and a table operation that is not in the array part or not of the kind it reads (below). (A third
kind leaves the code for the rest of the iteration: FINISH, after the three below.) The code
drops the values it has pushed, writes the locals of its site back to the frame (each live-in except a table, and each local the loop
declares that is in scope at the operation, from its register or from REGS; a frame slot that the parser shares between two blocks of
the loop has a register per declaration, and the site names the one in scope), stores every allocated register to REGS, and returns the
site's number. Each site has its own stub. The site is the innermost unit the operation is in: an assignment or declaration, a table
store, a condition of an `if`, `while` or `repeat`, or the start or limit of an inner `for`. `jit::run` then runs that unit in the
interpreter on the frame, and the loop goes on by one of three kinds of site:
- RAISE (a zero divisor): the unit raises the error the interpreter raises there (`exec` for a statement, `eval` otherwise), with the same
  message at the same line, and the error leaves the loop. The unit is pure until its stores, which come after its operands, so the
  interpreter reaches the same zero divisor. `INT_MIN // -1` and `INT_MIN % -1` do not fail in the interpreter (the helpers wrap, `-a`
  and `0`), so the code gives the same result without a deopt; the machine's `idiv` traps on that operand pair, which is why the
  divisor -1 is a separate case.
- STMT (a table store): the unit completes, and the code goes on at the statement after it. A table store assigns no local (see
  "Table elements"), so the registers of the locals are still right, and REGS holds the rest of the loop's state (the `for` counters), so
  `jit::run` enters the code again at the site's entry, which reloads the registers from REGS.
- COND (a table read in a condition): the unit is evaluated, and the code goes on at the entry of the condition's truth: the branch's
  target when the truth is the one the branch jumps on, else the code after the condition.
Only the first two are the interpreter's own operation: the unit is run as the interpreter runs it, so a metamethod, an error, a
hash-part lookup or a grow is what the interpreter does. The locals the code writes back are the frame's, as the interpreter has them at
that statement. The normal exit writes back only the live-ins the loop assigns, as before.
- FINISH (an operation whose result is not of the kind the code has it as: `math.floor` of a float beyond the integers, where the
  interpreter's result is a float, `math.tointeger` of a float with a fraction, where it is nil): the code cannot go on with that
  value, so it leaves for good at the site, with the locals written back, and `jit::run` has the interpreter run the statement the
  operation is in from its start, then the rest of the iteration (the site's chain of statements, as for a call whose result was
  not the kind expected, without the replay of a call), and the loop goes on in the interpreter from the next iteration
  (`tier_loop` returns 3) until the next takeover. Running the statement again is exact because nothing of it has taken effect: its
  stores come after its operands, and a site is refused where a call of the statement has already been made (`a = f(x) +
  math.floor(y)` with `y` a float is refused; `f(math.floor(y))` is not, the call comes after). Such a site needs the statements of
  the loop's own level, so the operation is refused in the condition of the loop and in a loop inside it. A FINISH counts in
  `jit_bailouts`. A loop whose code is left this way in more than a quarter of its runs, after eight, is given up
  (`TierLoop::jit_finishes`; the C tier's rule for a version that is abandoned): the loop goes to the C tier or stays interpreted.

**Table elements.** `a[k]` and `a[k] = v` for a live-in table `a` (a local the loop reads through and does not declare; the entry guard
checks it holds a table) use the array part of the interpreter's table (`Table` in nfcast.hpp): key `k` is `arr[k-1]` for `1 <= k <=
asize`, and an element is a 16-byte `Value`, its tag (a byte: nil 0, false 1, true 2, integer 3, float 4) at offset 0 and its payload at
8. The offsets of `arr`, `asize`, `meta` and `absent` are taken from the addresses of the fields in a probe object at the start of the
process (`table_offsets`), and the layout of a value is checked at each compile (`value_layout_ok`). Nothing is cached: the array moves
when the table grows, so `arr` and `asize` are read at each access.

What the code does, and where it deopts:
- a read as a number takes the element as an integer, or as a float when its other operand is a float (`a[k] < 2.5`, `a[k] + x` with
  `x` a float). An element of another tag (a nil, a boolean, a string, a table), or a key outside `1..asize`, is a deopt (COND or STMT, the
  unit is the one with the read); the interpreter then gives the value, which is what the interpreter does for a hole or a hash-part key.
- a read as a condition takes its truth from the tag: a boolean false or a nil is false, anything else true (the interpreter's truth, as
  `Value::truthy`). A nil is a deopt, since a metatable's `__index` could answer it; a key outside the array part is a deopt.
- a store `a[k] = v`: `v` is an integer or float (its static type), `nil`, `true`, `false`, or a copy of another table's element (the tag and
  payload are copied; a nil there is a deopt). The table must have no metatable (`meta` is null), else `__newindex` may apply; the key must be
  in `1..asize` for the store in place. A stored element takes the value's tag and payload, and `absent` is cleared, as the
  interpreter's `set_int` clears it. A key outside `1..asize` (an append, a key of the hash part, zero or negative) is stored too,
  with no deopt: see "Allocation and safe points". In a count run it is a deopt, as it was.
- the length `#a` of a live-in table: `asize` when the last element of the array part is not nil, else the interpreter's border
  (`Table::length`, through a helper). A table with a metatable is a deopt, since `__len` may answer: the unit's site in a
  condition or a store, a FINISH site when the value goes to a local (so a count run refuses that one).
- the key of a table operation is an integer expression, which may itself read a table element (`a[a[k]]`).
- counters: an index node is compiled only once it has specialized to the array-part node (`IndexArr`, `SetIndexArr`, the only classes
  `tier_view` maps to `K_INDEX` and `K_SETINDEX`), and its success path counts nothing, as the interpreter's does. A node that is still
  collecting feedback, or is generic, makes the loop refused, so no feedback record or generic read is skipped. A deopt counts in
  `jit_bailouts`, and the interpreter's own counters (`deopts`, the metamethod lookups) are updated by the unit it runs.
- a table element read into a local (`s = s + a[k]`, `local x = a[k]`). The element's kind is not known to the code, and the
  interpreter's value could be of another kind than the local the code keeps (a float where an integer is kept, a nil), which the
  code cannot continue past. So such a read is a guess with a FINISH site (see "Deopt"): the code reads the kind that the table's
  first element has when the loop is compiled (`peek_kind`: arrays are mostly of one kind), and an element of another kind, or a
  key outside the array part, leaves the code; the interpreter runs the statement from its start and the rest of the iteration,
  and the loop is taken over again at the next one. After four of those in one entry of the loop the interpreter keeps that entry
  (`TierLoop::jit_entry_finishes`). The same rules as for any FINISH site apply: not after a call of the same statement, not in
  the loop's own condition, not in a loop inside the loop. A count run refuses such a read as before: the interpreter runs the
  statement again and counts its reads again, and the ones the code made before it left are not set against that.
- an integer element beside a float operand: in float arithmetic whose other operand is a float local or constant (`w + a[k]`,
  `a[k] * 0.5`), an integer element is as good as a float one. The code takes either and converts the integer, as the
  interpreter converts the integer operand of such an operation. Not in a comparison, which is exact on an integer and a float.
- the code of a loop is made once, for the kinds its first takeover finds. A function whose loop is run on an array of integers
  and then on one of floats (`maxof(ai)`, `maxof(af)`) has the first kind compiled; the other calls fail the entry guard (a local
  of the other kind) or leave at the first elements, and run in the interpreter. The C tier's element is a number of either kind,
  so it has no such limit, and with the tier-up the loop ends there.

The element kind is checked at each access, not at entry: a table whose elements change kind between two takeovers runs the code with
the deopts the new kinds need, and gives the interpreter's result (a test in `tests/ast/jit.cpp` changes the elements between entries of
a loop). An entry scan of the array part was not used: it would cost a pass over the table at each takeover.

The guard still makes the entry safe: the deopt is only ever reached with the guard holding, so the frame has integers in its live-ins.

The bitwise operators do not fail on integers, so they add no deopt and no site. A float operation never fails (a zero divisor gives
`inf` or `nan`), and neither does `^`.


**Math functions.** The functions of "Native calls" (but `math.ult`: the code has no boolean values) are operations in the machine
code too, with the same three kinds of callee: a constant bound at load; a local, an upvalue or a global that holds the function when
the loop is compiled; the field `math.floor` once its node has settled (`K_FIELD`). A callee that is not a
constant is checked at every takeover (`Code::math_guards` in `entry_ok`: a binding that holds something else is a guard miss, and the
interpreter runs the loop). A frame at `State::max_depth` is not taken over when the code has one of these (`Code::native_ops`): the
interpreter's native call raises the stack overflow there.
- `floor`, `ceil`, `tointeger` of a float: `cvttsd2si`, which gives the smallest integer for a nan and for a float beyond the
  integers; that value is a FINISH (the interpreter has the float or the nil; -2^63 itself goes that way too, and comes back the
  integer). Then floor is one less when the truncation is above the float, ceil one more when it is below; tointeger wants them equal,
  else FINISH. Of an integer: nothing.
- `min`, `max`, up to 8 arguments of one kind: `cmp` and `cmovg` / `cmovl` on integers, `minsd` / `maxsd` on floats with the operands
  placed so that the instruction's rule for an unordered pair (the second operand) is the interpreter's (the first argument stays). An
  integer and a float together are refused: the result has no static kind.
- `fmod`: two integers as the interpreter (a zero divisor is a RAISE deopt, -1 gives 0, else `idiv`'s remainder); otherwise the
  interpreter's `std::fmod` through `jit_cfmod`.
- `sqrt` is `sqrtsd`, `abs` a negation or a cleared sign bit (as before); `sin`, `cos`, `tan`, `asin`, `acos`, `exp`, `log` (one
  argument) and `atan` (one or two) call the libm function the interpreter calls, through a wrapper (`jit_sin` ...).
- A call among the arguments (`math.max(f(i), 2.5)`) is made through the call helper as before; the kind it is expected to give is
  the context's, a float for the functions of floats, and for `min` and `max` the kind of a leaf among the arguments. A last argument
  that may be several values is refused where the function would look at the others (`min`, `max`, `log`, `atan` with one).
- These calls are not calls for the rules below ("two calls in one statement", the order of a call's operands): their kind is known.
- In a count run (`NFCAST_JIT_COUNT`, "JIT counts") a function read from a global or from the field stays what it was, a call
  through the helper or a refusal: the interpreter counts the read of the global and of the field on the line of that node, and
  the operation would not.

**Allocation and safe points.** A store outside the array part is made by the code. An append with room (the key is `asize + 1`,
`asize < acap`, the hash part is empty and the value is not nil) is done in place: the element is written and `asize` is one more,
which is all `Table::set_int` does then. Any other store outside `1..asize` calls `jit_store_helper`, which calls `Table::set_int`,
the routine the interpreter's `SetIndexArr` calls for the same store; so the array part grows, takes over the keys that waited in the
hash part, and the hash part is written exactly as in the interpreter. `Stats::jit_grows` counts the helper's stores. An error of
the store ("not enough memory" from `check_limit`) is caught in the helper and raised by `jit::run` after the code has left
through the statement's site, with the locals written back, as a zero divisor's error is.

What the collector must see: allocation never collects (`gc_alloc` only adds to `State::bytes`), and a collection runs only at a
safe point, with the frame slots between `State::stack` and `State::top` as roots. The interpreter's safe point in a loop is at
the end of an iteration (`loop_edge`). Every table the code uses is in a frame slot, or inside a table that one holds: a live-in, or
a table local that is written to its slot when it is assigned ("Tables made in the loop"). So the helper has nothing to root, and at a loop edge the frame
names every collectable value the code can reach, whatever the code's words hold. What the code lacked was the safe point itself:
a loop that appended two million elements, or called a function that made garbage, ran no collection until it ended, and did not
find `State::memory_limit` where the interpreter does.

So a loop that can allocate (it has a table store or a call) tests a word of its register array at every loop edge the
interpreter has: the end of a `while`, `repeat` and `for` body, of a loop inside the loop too, where `continue` arrives. The helper
of a store, the helper of a call and `jit::run` (at entry, and after a unit the interpreter ran) set the word when a safe point
would do something (`safepoint_due` in `nfcast_impl.hpp`: the threshold is passed, the limit is passed, or `gc_stress`). When it
is set the code leaves through a site of kind SAFEPOINT: `run` writes the locals back, calls `safepoint`, and enters the code
again at that site. `Stats::jit_safepoints` counts those; they are not bailouts. The cost in the loop is a compare of a memory
word with zero and a branch not taken, and a loop with no store and no call has none. "not enough memory" is raised at the same
edge as in the interpreter: `tests/ast/jit.cpp` runs three loops that append under a limit of 3 MiB inside `pcall` and compares
the message and the lengths of the tables, which say at which iteration it was raised.

The stress mode is the interpreter's: with `State::gc_stress` (`NFCAST_GC_STRESS=1`) every loop is compiled with the safe points,
the word is set after each, and the code leaves for a full collection at every loop edge. `tests/ast/jit.cpp` runs its table
cases, the version cases and the two generated table batches a second time that way, the whole test passes with
`NFCAST_GC_STRESS=1` in the environment, and `tests/ast/fuzz_tier.sh` takes the variable too. A count run (`NFCAST_JIT_COUNT`)
has neither the helper nor the safe points: an append is a deopt there, as before.

**Tables made in the loop.** A constructor whose items are single values and whose keys are constant strings (`{}`, `{x, y}`,
`{x = i, y = 0.5, i}`; `jit_view` gives it the kind `K_TABLE`, which the C tier never sees) is compiled as the value of a table local,
in a declaration or an assignment, and as the value of a store to an element or a field. The items (numbers, `nil`, `true`, `false`,
table locals, elements and fields that are tables) are computed into a stack area, and `jit_table_helper` builds the table with
`TableNode::build`: the interpreter's allocation and its stores in its order, so the keys come out of `pairs` in the same order.
An error of the allocation ("not enough memory") leaves the code as the one of a store does.

The rule that keeps this sound: *at a safe point, and at every call that can run script code, each table the code can still use is
in a frame slot, or in a table that a frame slot holds.* Collections happen nowhere else.
- A table local (a live-in or one the loop declares) has a word for its address, and the code writes the tag and the address to the
  local's frame slot in the same statement (`Gen::frame_store`; `Code::base_reg` has the address of the slots). No site writes a table
  local back: the frame has it already, for the interpreter's units, for the end of the loop and for the collector.
- A table that is not in a local (`ps[i]` in `ps[i].x`) has a word of its own that only its operation reads. No safe point and no script
  code comes between: a value computed with a call is refused in such a store (the operation would deopt after the call).
- A new table is in no slot between the helper's return and the store that takes it. Nothing collects there, and the helper also puts
  it in a slot that `jit::run` pushes for as long as the code runs (`JitCtx::troot`), so a later change that allocates in between
  has it rooted.
- A slot that two blocks share is a table in one and a number in the other. The sites write back the number local that is in scope;
  the slot of a block that has ended may keep a dead table alive, as the interpreter's does.

A deopt after the allocation (`t[i] = {i}` where `t` has got a metatable) runs the whole statement in the interpreter, which makes another
table; the first is garbage that nothing has seen, since the items have no side effect. A deopt among the items of `local p = {a[i],
i}` runs the declaration, and the code goes on with the table the interpreter put in the slot (`rejoin_table`). An element or a field
that is read into a table local and is not a table is a FINISH, as for a number of another kind.

The kinds. What a table's elements and fields are read as is a guess from the table that is there when the loop is compiled (the
live-in, its first element, the field of that), or from the items of the constructor; each read checks the tag. `Code::peeks` says
for a live-in whether its elements were read as tables, so a table of numbers gets another version.

**Fields.** `t.name` as a number, a table or a condition, and `t.name = v`, once the node has settled on tables (`FieldTab`,
`SetFieldTab`). The interpreter's node caches the index of the hash part's node that has the key; the code has the index as a
constant, from the table that is there when the loop is compiled (for a constructor's table, one built from it then), and compares
the capacity and the node's key (`Gen::field_addr`). Tables built the same way have their keys at the same nodes. Any other table is
looked up by `jit_field_addr` (`Table::find_str`). A field that is there and not nil is written in place, whatever the metatable, as
`SetFieldTab` does; any other store is `Table::set_str` through a helper when there is no metatable, else a deopt. A missing field in a
condition is false when there is no metatable, else a deopt. A count run refuses fields and constructors.

**Cold code.** The JIT compiles a loop after a few iterations when the threshold is low, and a branch may first run much later, so the
node of a table access in it has not settled. That made the loop refused for good. Now the code leaves at such an access
(`K_COLD`; a FINISH site): the interpreter runs the statement and the rest of the iteration, the node settles and is replaced, and the next
takeover sees that (`Code::traps`) and makes a version with the access compiled. The version before it is not entered again, and it is kept,
since an activation further up the stack may be running it; there are at most 16 per loop with those. Leaving there is not a
bailout.

**Versions.** A loop's code is made for the kinds its live-ins have at the takeover that compiles it, and for the kind of the
elements it reads into locals (the first element of each table then). A function called with another kind (`dot(ai, af)` after
`dot(af, af)`, `maxof(af)` after `maxof(ai)`) failed the guard, or deopted at the first element, on every such call. The loop now
has up to four versions of its code (`Code::versions`; the first, which the tier holds, owns the others, so nothing changes in
`nfcast_tier.cpp`). `entry_ok` takes, in this order: a version whose guard holds and whose element kinds fit the first element of
each table now (`Code::peeks`); a new version, compiled for this frame, when the slots that held numbers hold numbers and the ones
that held tables hold tables; a version whose guard holds, which then deopts at the elements; else it is a guard miss. `jit::run`
runs the version chosen. A version the loop is refused for (an integer sum that would take a float) is tried twice and then no
more. `Stats::jit_versions` counts the versions after the first; each is in `jit_compiled` too, and the profile names it
(`for loop at tables.lua:14 in local 'dot' (version 2)`). The count of iterations that asks the C tier for the loop is the first
version's, shared. A count run keeps to one version.

**Counters** (`State::stats`, all zero unless the JIT is on): `jit_compiled` (loops encoded), `jit_entries` (takeovers that ran the loop
to its end), `jit_guard_misses`, `jit_bailouts` (times compiled code handed a unit back to the interpreter: a guard miss, or a deopt, which
for a zero divisor raises the error and for a table operation goes on), `jit_refused` (loops refused at compile time, counted once per
loop), `jit_grows`, `jit_safepoints` and `jit_versions` (above; the driver's `--stats` prints the three on a line `jit-alloc:` after
the `jit:` line), `jit_call_mismatches` (calls whose result was not the kind the code expected: the interpreter finished that iteration, see "The
calls to Lua functions"; a callee's error is not counted here, it leaves the loop as the interpreter's does, and neither is a mismatch a
bailout).

**The code.** One 64-bit word per local and per hidden variable of a `for` in an array whose address is in RBX. The four words with the
most references (weighted by loop depth, so the loop's control variables come first) live in R12-R15 for the whole loop instead: they
are loaded at the entry, after the guard, and stored back in the epilogue, which every exit of the loop reaches (the loop has no other
exit). A binary operation with a constant or a local operand reads it directly; only two compound operands keep the left value on the
machine stack. A single assignment or declaration stores its value straight to its word.

**The calls to Lua functions.** A call `f(args)` in a loop is compiled when `f` is a global, an upvalue, or a local of the loop's function
that the loop does not compute with or assign (a function is never a register: the callee is read through its node at each call, so a
callee that the loop reads as a local is read from the frame or its cell); the arguments are numbers of the subset, with no call among
them; and the call is a statement, an operand of an arithmetic operation or a comparison (its kind is the other operand's), or the value
of an assignment or a declaration (the target's kind; a declaration takes an integer; a call that is the last value of a list of the
same length takes its first value, as the interpreter's truncation does). A statement has at most one call. The code
passes the run's context, the call node, the arguments (words in the stack area of the call; a float is its bits) and the kind it
expects of the result (`jit_call_helper`, in `nfcast_jit.cpp`). The helper calls `CallBase::call_args` (`nfcast_nodes.cpp`): the
interpreter's own call path, the function evaluated first, the line of the call set, `call_value` run with the call node as the place
of the error, so the messages, the traceback, the arity adjustment and the return rule (the first value, nil for none) are the
interpreter's. It does not dispatch, so the node is not respecialized and the node the tier was given stays in the tree.

The errors. A C++ exception never unwinds through the machine code: the helper catches it and keeps it in the run's context, and
`jit::run` rethrows it after the code has left, with the locals written back, so the error leaves the loop as the interpreter's
does (the callee's frames were unwound by the callee's own code, as in the interpreter). A callee runs once: no deopt re-runs a unit
that has a call. A division, or a table element that deopts, after a call in the same statement is refused, since its deopt would run
the statement, and the call, again; the same operations before the call are fine (the deopt runs the statement, and the call has not
happened).

The kinds. The helper returns the result's word when it is the kind the code expects (an integer, or a float). Another kind (nil, a
boolean, a string, a table, or a float where an integer is expected) makes the code stop at the call's site, with the locals written
back, and `jit::run` finishes the iteration in the interpreter, which is exact: the statement the call is in runs with the call node
returning the value (`CallReplay`, set on the node only for that frame, so its arithmetic, its errors and its store are the
interpreter's; an inlined call node, `InlineCall`, overrides `eval` and `exec` and checks it as well, or the inlined body would run and
call the callee a second time), then the rest of each enclosing block of the loop's body (the site's chain of statements, as they are in the tree now:
the replacement of a node by a respecialization is followed through `jit_current`), then the end of the iteration as the loop node does
it (a repeat's condition, a numeric for's count or test, a while loop's edge). The loop then goes on in the interpreter from the next
iteration: `tier_loop` returns 3 with the state of that iteration (`TierLoopState`, which a numeric for loop node takes), and the node
continues. `jit_call_mismatches` counts these. The loop is taken over again at the next iteration edge if its entry guard holds.
A local of the loop has the type the code gave it; the interpreter stores the value it has, so a local that changed its kind is left
to the interpreter (the guard refuses the next takeover when a live-in is not of its type).

The refusals of calls (each makes the loop refused, `jit_refused`): a call in a loop inside the loop (the outer loop is refused, and
the inner loop, a loop of its own, is taken over with its call); a call in the condition of the loop itself; a call among the arguments
of a call; a callee that is not a global, an upvalue or a local (a library function as a field, `string.len`, is refused; a copy of it in a
global is not; the math functions are operations, see "Math functions"); more than one call in a statement; a division, or a table element that deopts, after a call in its statement; a call
whose kind is not known (an operand of unary minus, a call as a whole condition, the value of a table store, a table key); more than 16
arguments; a multiple-value last argument of the call.

**The calls.** The code calls the interpreter's own functions, each through a wrapper in `nfcast_jit.cpp` whose address is embedded in the
code (`mov rax, imm64; call rax`), so the results are the interpreter's bit for bit:
- `^`: `jit_pow` (`flt_pow`, so an exponent of 2 is `a * a` and the libm `pow` is the one the interpreter calls). The operands are in xmm0
  and xmm1, the result comes back in xmm0.
- float `//`: `jit_fidiv` (`floor(x / y)`, as `arith_numbers`), and float `%`: `jit_fmod` (`flt_mod`). Both take xmm0 and xmm1.
- an integer against a float, `<`, `<=`, `>`, `>=`: `jit_lt_if`, `jit_lt_fi`, `jit_le_if`, `jit_le_fi` (`nfcr_lt_if` and its kin). The
  integer is passed in RDI and the float in xmm0 whichever side they are on; the result (0 or 1) is in RAX.
- an integer against a float, `==` and `~=`: `jit_eq` (`raw_equal` on the two values); `~=` negates the result.
- a numeric `for` loop of integers whose limit is a float: `jit_forlimit` (`nfcr_forlimit`), the limit in xmm0 and the step in RDI.
  It returns a pair (RAX the limit, RDX whether the loop runs), which the code tests.
Before each call the stack is 16-byte aligned (an extra `sub rsp, 8` when the pushed values and the saved registers sum to an odd
count). Nothing is kept in a caller-saved register across a call: RAX, RCX, RDX and the xmm registers are dead at the call, the values
pushed for a compound operand are in memory, and RBX and R12-R15 are callee-saved. None of these functions can fail, so no operation
of a call is a deopt site; the code has no other side effects, so the exception does not change the reasoning above (whatever the entry
guard does not cover cannot be observed before the loop ends).

**NaN signs.** A nan made from two nan operands (`nan + p` with both nan) takes the sign of one of them: SSE takes the first source
operand's, but the C code of the interpreter takes whichever operand its compiler puts first, which differs between the back ends and
the operands' order. The JIT's results for every operation with one nan operand are the interpreter's, and for two nan operands they
agree in value and differ at most in the sign of the nan. The C standard leaves that sign to the implementation. The explicit cases of
`tests/ast/jit.cpp` compare the printed results exactly; the generated mixed batch compares them with the sign of a nan dropped.

The code is generated twice, first with every word in memory to count the references, then with the allocation.

Speed, the pathb build, `NFCAST_TIER=sync NFCAST_JIT=1 driver --jit`, wall time on a shared 4-core machine (about +-10%), medians:
`local s = 0 for i = 1, 100000000 do s = s + i * i end` took about 0.18 s with the JIT as of 4e2b26a6b (every word in memory, the left
operand on the stack), 0.164 s with the register allocation, and 0.117-0.120 s with the leaf operands (10 interleaved runs each, two
batches). `s = s + i` (100M) went 0.143 s, then 0.178 s with the register allocation alone, then 0.099 s with the leaf operands. The
10M version of the first benchmark went from 0.025 s to 0.020 s. The C tier (`NFCAST_TIER=sync`, the JIT off) runs the same 100M
benchmark in 0.050 s and the 10M one in 0.013 s, so the JIT is about 2.3 times slower on this loop. With the `//` and `%` slice (the
deopt), the 100M benchmark was no slower: six interleaved runs of each build gave medians of 121 ms before and 124 ms after (process
start included; the noise is the same +-10%). The loop has no division: its body is unchanged, and only the exit path differs (the
same instructions, reordered). A binary operation whose
two operands are both compound (`(a + b) * (c + d)`) still keeps its left value on the machine stack. Measured on the same build with
`local s = 0 for i = 1, 100000000 do s = (s + i) * (i + 2) end`: 0.161-0.171 s with the JIT, 0.152-0.157 s with the C tier (JIT off, three
runs each), against 0.103-0.124 s for `s = s + i` with the JIT. The stack costs nothing measurable here, so this is not worth a change.

**Table elements in the tests.** `tests/ast/jit.cpp` has a table section: fifteen cases with their expected counters (compiled and
entered with a deopt; refused), each compared with the interpreter. They cover booleans, integers and floats in the array part; the
benchmark's sieve (with n = 2000, whose keys start at 2 and so sit in the hash part); reads past the array part and in the hash part; a
hole read as false and in a comparison (the interpreter's error); a metatable's `__index` and `__newindex`; a table written in a loop
whose stores grow it; keys zero and negative; an element that changes kind between the takeovers of one loop; and the refusals (a
float key, a table read after a call in one operation). The generated table batch is 300 programs over a table of
integers, floats and booleans with a hole, stores and conditions at keys that run past the end, copies of elements and arithmetic on
them; each agrees with the interpreter, JIT on or off. With the appends: thirteen more cases (appends at `#t + 1` and at a counted
key, the length in a `while` condition and with a nil at the end, keys stored ahead and the gaps filled, elements of every kind,
a table that shrinks, `__len`, appends in nested loops with `continue` and from a float loop, a callee that makes garbage), the
cases and the batches again with a collection at every safe point, the loops under a memory limit, and six version cases
(integers and floats in turn, the four pairs of a dot product, eight kinds of entry for four versions, a loop refused for the
other kind, a table local that is a number later, named varargs). `tests/ast/cases/jit_append.lua` is the same ground against a
real Lua 5.4 in every configuration of `run.sh`, and `FUZZ_TABLES=1` gives `tests/ast/fuzz_tier.sh` segments whose loops append to
tables, store past their end and into the hash part, and read them back (off by default, so the programs of a seed are as before).
For the tables made in loops and the fields: nineteen more cases, also with a collection at every safe point, two loops of constructors
under a memory limit, `tests/ast/cases/jit_ctor.lua`, and `FUZZ_CTORS=1` for the fuzzer (off by default, drawn last). A program of
`FUZZ_TABLES=1` can make a table with a hole at its start, whose length nfcast and Lua give differently, both being borders: seeds 582
and 1140 of six functions differ for that with the tiers off too.

**The sieve.** `sieve(200000)` of the benchmark (`bench4/sieve.lua`: ten calls, a store loop from 2 to n, the sieve, a count) prints
179840 with the JIT on and off. It stores from index 2, and key 1 is never stored, so the table's keys all sit in the hash part, the
array part stays empty (`Table::absorb` moves only the key asize+1), and every access is a deopt: about 7.8 million in one run. Its time
with `NFCAST_TIER=sync` is 1.41 s with the JIT off and 1.27 s with `--jit` (medians of five runs, the same machine, wall time). The same
kernel with the store loop from 1 (`a[i] = true` for `i = 1, n`) keeps the keys in the array part: its deopts were the 200000 appends of the
store loop per call (`asize + 1` grows the array, which was a deopt and is now done by the code, see "Allocation and safe points"), and the
rest of the kernel runs in the machine code. Its time was 0.62 s with the JIT off and 0.16 s with it, the same result. The benchmark's sieve needs its keys in the array part to gain from the JIT, so as the benchmark is written this JIT gains
nothing on it (the speed-up above is the deopt path, not compiled array access); the interpreter's table is not changed here.

**Verification.** `tests/ast/jit.cpp` runs a set of loops (the refusals, the guard miss, the wraparound, nested and re-entered loops,
`break`, the conditions, `//` and `%` on positive and negative operands, the smallest integer divided by -1, the deopts: a zero
divisor in an assignment, a condition of a `while` or `repeat`, the limit of an inner `for`, a compound operand with a value pushed, and
a float loop that divides an integer by zero; the bitwise operators on positive, negative and large operands, shifts by 0, 63, 64, 65 and
negative counts, and a division and a modulo by zero under `pcall`, which the interpreter raises with the same message with the JIT on or
off; the float for loops with a float start, a negative float step, nan starts and limits, the integer loops with float limits (clipped,
nan, a loop on the wrong side, huge limits), the integer-float comparisons beyond 2^53 and 2^63 with nan, inf and -0.0, float `//` and
`%` with zero, nan and inf divisors, and a numeric for whose start changes kind between entries), and 1200 generated loops (300 with
arithmetic, `//` and `%` by nonzero constants, 300 with the bitwise operators, 300 with floats: `+ - * / ^`, unary minus, the float
comparisons, and integers mixed in, and 300 mixed: integers and floats in one loop, comparisons and `//` and `%` of an integer with a
float, float loops with constant steps and nan-or-bounded starts and limits, and integer loops with float limits) with nested ifs,
whiles and wrapping arithmetic; each must give the interpreter's result (the mixed batch with the sign of a nan dropped, see "NaN signs"),
the counters must say what the case expects (a deopt is one `jit_bailouts`, and the error is the interpreter's), and the generated
loops must all compile and be taken over. Checks on the verification run (`tests/ast/run.sh`, both back ends, the same counts on each, `LUA` unset so the bytecode part is
skipped): engine 252, tier 384, jit 208 (before the table elements: jit 179; the tier and engine counts are unchanged).
With the math functions (below): engine 267, tier 456, jit 394, on both back ends; jit.cpp has a section of twenty explicit cases
with their counters and 600 generated programs with the functions (bound, as fields, and through locals; 621 loops compiled, 143
refused, 141 bailouts), each against the interpreter.
`tests/ast/run.sh`
runs it, and it also runs every `tests/ast/cases/*.lua` program with the tier on and the JIT on (`--jit`), against the output of a
real Lua 5.4. In the sandbox this was written in, `tests/ast/tier.cpp` fails two checks of "a host that ignores SIGCHLD" (lines 685 and 691
of the file): the unmodified HEAD fails the same two, with the same output, so they are the environment's, not the JIT's.

**A store and the load after it.** `Asm::load` leaves out the load of a word into the register the instruction just before stored
it from, when no path reaches the load without passing the store: `s = s + i` followed by a read of `s` no longer moves `s` back into
RAX. Every jump lands on a label (a deopt's re-entry too, through the dispatch at the end of the code), so the question is whether a
label bound between the two is a jump target. Statement boundaries bind one (the statement's `cont`, an entry for the deopt sites
that need it), but most are never jumped to. Whether one is can only be known once the code is complete: a loop's back edge and an
entry made by a later site come after the bind. So the answer comes from the first pass of the register allocation, which emits the
same labels and the same jumps (`Asm::targets`), and the second pass leaves out the load when none of the labels bound in between is
among them. The second pass records the labels it crossed and `compile` checks them against its own jumps (`Asm::reloads_ok`); if one
is a target after all, it generates the code once more without crossing any label. (Over the 3100 loops of `tests/ast/jit.cpp` that
check has never failed: 276 loads were left out across a label.)

`Asm::bind` also takes out a `jmp` to the label it binds when the jump is the last instruction (labels bound after the jump move back to
its start): the last block of an `if` without `else` ended with a jump to the `if`'s end, bound right after the label of
the false branch (`Gen::conditional`). There were 404 in those 3100 loops.

On `s = s + i * 3; if s > 1000000 then s = s - 999999 end` over 200M iterations (`tests/ast/profile/jit_hot.lua`'s loop), both
together take the run from about 354 ms to about 286 ms (medians of 5 runs of the `tests/ast/driver.cpp` driver, a shared machine);
the first part, the load right after a store with no label between, had taken the 100M-iteration run from about 141 ms to about 133
ms. `tests/ast/jit.cpp` checks that this loop's code has no register move undone by the next one, and that no loop it compiles has a
jump to the next instruction.

**perf.** `NFCAST_JIT_PERF` tells perf about every loop the JIT maps (off when unset; `perf_note` in `nfcast_jit.cpp`). Each loop is
named `nfcast_jit:<chunk>:<line>:<while|repeat|for>`, the line being the loop's.

- `NFCAST_JIT_PERF=map` (or `1`) appends `START SIZE NAME` to `/tmp/perf-<pid>.map`. `perf record` then `perf report` counts samples per
  loop instead of as unknown addresses, but `perf annotate` cannot show the instructions: the map has no bytes.
- `NFCAST_JIT_PERF=dump` writes `jit-<pid>.dump` (perf's jitdump format, version 1: the header and one `JIT_CODE_LOAD` record with the
  code bytes per loop) in `NFCAST_JIT_PERF_DIR`, default `/tmp`, and maps the file once with execute permission, which is how perf
  record finds it. Use it as:

  ```
  NFCAST_TIER=sync NFCAST_JIT=1 NFCAST_JIT_PERF=dump perf record -k mono -g ./driver --jit prog.lua
  perf inject --jit -i perf.data -o perf.jit.data
  perf annotate -i perf.jit.data nfcast_jit:prog.lua:12:for
  ```

  `-k mono` is needed: the records carry `CLOCK_MONOTONIC` times, which perf matches with the samples. Before each load the dump
  has a `JIT_CODE_DEBUG_INFO` record (id 2): one entry per run of bytes with one Lua line (`Code::pc_lines`, the table the sampler
  names lines by), with the chunk as the file name, so `perf inject --jit` gives each loop's ELF a line table and `perf annotate`
  shows the Lua line of each instruction. `tests/ast/jitdump_check.c` checks the layout and the lines of a loop in `tests/ast/run.sh`.

Limits: a loop's code is unmapped only with its function, and neither file says when (the map has no unload; the dump relies on the
times of later loads at the same address). Checked here: the dump's layout with a parser of the specification and the code bytes with
`objdump -D -b binary -mi386:x86-64`; perf itself was not available on the machine this was written on.

### JIT profile: sampling the machine code of the loops

A sampling profiler of the compiled loops, per instruction, built in and opt-in (`lib/ast/nfcast_jitprof.hpp` and `.cpp`; x86-64 Linux
only, like the JIT: elsewhere `prof::available()` is false and the report says so). It is the idea of a JVM agent that samples the
instructions of JIT-compiled methods, reimplemented here with nothing but libc: no unwinder, no disassembler, no dependency.

**Switching it on.** `NFCAST_JIT_PROFILE=1` (or `=<hz>`, a rate of 2 or more; the default is 997 Hz, a prime, so that the samples do not
beat with a loop whose period divides a millisecond) in the environment of any program: the first loop the JIT compiles reads it, starts
the profiler, and the report is written at exit (`atexit`). The test driver takes `--jit-profile` (which implies `--jit`; the tier must
be on, `NFCAST_TIER=sync`) and writes the report when the program ends. From C++: `jit::prof::start(hz)`, `stop()`, `report(options)`,
`totals()`, `samples_of(name)`, `reset()`, and `for_each_profile(f)`, the profile as data for an exporter (per loop: name, freed or
not, samples, a copy of the bytes, and per instruction its offset, length, line and samples; it works after the sampling stopped).
The report goes to stderr, or to the file `NFCAST_JIT_PROFILE_OUT` names.
`NFCAST_JIT_PROFILE_CONTEXT=<n>` shows the instructions with samples and n on each side (default 2; `all` shows every one),
`NFCAST_JIT_PROFILE_ALL=1` also shows the loops that have no samples, and `NFCAST_JIT_PROFILE_DISASM=1` adds objdump's decoding of each
instruction when `objdump` is on the PATH (the bytes are written to a temporary file and `objdump -D -b binary -m i386:x86-64` reads
it; the offsets are the code's). With it off, `compile` reads the variable once and `Code::~Code` tests one pointer; nothing is installed.

**How.** A POSIX timer on the CPU-time clock of the thread that compiles a loop (`timer_create(CLOCK_THREAD_CPUTIME_ID)` with
`SIGEV_THREAD_ID`; the loops run on the thread that compiles them) sends it `SIGPROF`; `setitimer(ITIMER_PROF)` is the fallback when
that fails. The handler is async-signal-safe: it reads the interrupted instruction pointer (`uc_mcontext.gregs[REG_RIP]`), looks it up
in a fixed table of 512 atomic pointers to the live regions (read without a lock), and adds one to the counter of that byte of the
region (relaxed atomics); a sample in no region counts as outside. It allocates nothing, takes no lock and does not unwind. A `SIGPROF`
that is not its own (a `SI_TIMER` signal with another timer's value, a `kill`) goes to the handler installed before, which `stop()`
puts back. `jit::compile` registers the code right after `mprotect` (`prof_register`: the range, a counter per byte, a copy of the
bytes and of the encoder's tables), and `Code::~Code` unregisters it before `munmap` (`prof_unregister` clears the slot and keeps the
record), so the loops of a State that is gone are in the report at exit, with their bytes. Records are freed only by `reset()`.

**What the encoder records** (`Code`, filled whether or not the profiler runs; nothing in `run()` reads it): `name` ("for loop at
test:3 in main chunk": the kind, the chunk, the line of the loop and the function it is in); `code_bytes`; `insn_starts`, the offset
of every instruction (each `Asm` helper that begins an instruction marks the offset before its first byte; the code holds no data, so
the marks split it exactly: `tests/ast/jit.cpp` checks them against objdump's decoding of every loop of its cases and of a generated
batch, and they agreed on all 118 loops of `tests/ast/cases` as well); and `pc_lines`, the source line of the code from each offset on
(the line of the statement, condition or loop header being encoded; the prologue, the loop's step and test, the exits and the deopt
stubs carry the loop's own line).

**The report**, a real run of `tests/ast/profile/jit_hot.lua` (`NFCAST_TIER=sync driver --jit-profile`, with `NFCAST_JIT_PROFILE_DISASM=1`):

```
nfcast JIT profile: 58 samples at 997 Hz (thread CPU time, timer_create): 58 in compiled loops (100.0%), 0 outside (0.0%)
  0.230 s of process CPU time sampled: 253 samples a second
  outside: the interpreter, the C tier, the helpers the loops call, the library (the stack is not walked)

[1] for loop at jit_hot.lua:4 in main chunk: 182 bytes, 48 instructions, 58 samples (100.0% of all)
    by line: line 6 37.9%, line 5 34.5%, line 4 27.6%
    offset  bytes                            line   samples       %  instruction
    ...
    000033  4c 89 f8                            5         5    8.6%  mov rax,r15
    000036  48 c7 c1 03 00 00 00                5         3    5.2%  mov rcx,0x3
    00003d  48 0f af c1                         5         4    6.9%  imul rax,rcx
    000041  48 89 c1                            5         5    8.6%  mov rcx,rax
    ...
```

Per loop, most samples first: its name, size, instructions and samples (and "code freed" once its `Code` is gone), the share of each
source line, then the instructions: offset, bytes, line, samples and their share of the loop's. The loops without samples are listed by
name at the end.

**Limits.** The instruction pointer of an interrupted thread is at the instruction that was about to run, so a sample counts against
the instruction after the one that took the time (the skid of every timer-based profiler; read the counts by neighbourhood, not by the
single instruction). The kernel checks CPU-time timers at its tick, so the rate is at most the tick's (often 250 Hz, as above, whatever
was asked); the report gives the rate it got. The stack is not walked: the time of a helper the code calls (`jit_call_helper` and the
Lua function it calls, `jit_pow`, ...) is outside, not the loop's. Only the loops compiled while the profiler runs are profiled, and at
most 512 at a time (the report counts the others). A thread that compiles no loop has no timer; under the `setitimer` fallback the CPU
time of the whole process is sampled and a sample may land on any thread. A program that has its own `SIGPROF` handler keeps it called
for its own signals, but a signal that arrives while `stop()` puts it back may be lost.

### JIT counts: exact instruction counts of the loops

The sampler above says where the time goes, roughly; the counters say exactly how often every instruction of a compiled loop ran, and
so the instructions retired (Ir) per Lua line, as callgrind counts them (`lib/ast/nfcast_jit.cpp`, `add_counters`; the runtime is in
`lib/ast/nfcast_jitprof.cpp`, `count`). The file also has the bytes each line reads and writes (below). Opt-in, read when the
first loop is compiled:

- `NFCAST_JIT_COUNT=FILE` (`%p` in the name is the process id): the counts are written at exit in callgrind's format, a function per
  loop (its `nfcast_jit:<chunk>:<line>:<kind>` symbol), its Lua lines, and its calls of the interpreter's helpers (`jit_pow`,
  `jit_call_helper`, ...) with their counts. `callgrind_annotate` and KCachegrind read it. `NFCAST_JIT_COUNT_INSTR=1` writes it per
  instruction instead (`positions: instr line`, the addresses the code was mapped at).
- The loops' bytes leave out what a table growing copies (the interpreter's counts include it), also for a store the code leaves to
  the interpreter.
- `NFCXX_PROFILE_IR=FILE` in a program built with `./nfcxx --profile-ir` (docs/notes/profile-ir.md): each loop is registered with that
  runtime as an object of its own, so the file has the interpreter's C++ functions and the JIT's loops together, each by its Ir.
  A call edge from a loop names the helper by the JIT's name for it (`nfcast::jit::jit_pow`), not by the compiled function's name
  in that file (EDG's name of a function in an anonymous namespace), so the two are not joined.
- From C++: `jit::count::enable(path)`, `enabled()`, `for_each(f)` (per loop: its Ir, its Ir per line, and every instruction's count,
  offset and line, and its bytes per line; the loops whose code is gone are kept), `write(path)`, `reset()`.

With it off, nothing changes: the code is the same bytes, and `compile` reads the variables once.

**Bytes.** The file's events are those of "Counts per line": `Ir Dlb Dsb Slb Ssb Du` (the last three are 0), so `prof2sql`
imports it and `complexity` fits the bytes. `Dlb` and `Dsb` mean what they mean there, not what the machine code moves: 16 for a
table element read or stored (an element tested in a condition, or copied into a store, is a read), and 16 for the global a
call of a global function reads. Locals, upvalues and registers count nothing. No counter is added for them: the encoder notes
which instructions make an access, and each ran as often as its segment. An access the code leaves to the interpreter (a deopt:
a store that grows the table, a nil, an element of another kind) is added when it leaves, so those figures too are the
interpreter's. `tests/ast/counts/jitbytes.lua` checks both against exact figures: after the takeover the JIT's bytes of a line
are the count build's for the same iterations. What this file does not have: the iterations before the takeover (`loop_threshold`
of them, run by the interpreter), the functions the loops call, loops the JIT refuses, the rest of an iteration (and of the loop)
that the interpreter finishes after a call returned another kind of value, and what a table growing copies. For the whole run
in one file, use a count build with `NFCAST_COUNT_LINES` as well ("Counts per line", "With the JIT"). The `NFCXX_PROFILE_IR` path has no bytes for the
loops: the byte events of that runtime are machine bytes, and the two are not mixed.

**The C tier stays out of a count run.** What it took over would be missing from this file, which is of the JIT's loops (it can take
part in the counts per line: "Counts per line", "The C tier"). While the JIT counts (`NFCAST_JIT_COUNT`, `NFCXX_PROFILE_IR` or `count::enable`, with the JIT on), it compiles no
function and no loop and the loops do not tier up ("JIT tier-up"), so the counts go on for as long as a loop runs. Loops the
JIT refuses stay interpreted. 

**How.** The code is generated as before; then it is laid out again with an update before each segment, a straight run of the code
entered only at its first instruction: the entry, every jump target, the instruction after every conditional jump, jump and return.
Every jump of the code is a rel32 field the encoder recorded with its label (`Asm::fix_list`), and the code has no other pc-relative
operand and no data, so moving the instructions is a matter of recomputing those fields; a jump to a segment lands on its update. The
counters follow the code in the same mapping, on pages of their own that stay writable (the code's pages are made read and execute as
before), so the update is RIP-relative: `add qword [rip + counter], 1`, 8 bytes. That writes the flags. Where they may be live at a
segment start (an instruction reached from there reads them before one writes them: `jp` then `jne` on one `ucomisd`, a second
conditional jump on one comparison), the update is `mov r11, [rip + c]; lea r11, [r11 + 1]; mov [rip + c], r11`, which leaves them
alone; R11 is the one register the encoder never uses. The decision reads the bytes (`flag_use`, `flags_live`, following jumps); an
instruction it does not know counts as reading the flags, so the flag-safe form is the default. Of the 2,627 segments of the 114
programs `tests/ast/jit.cpp` runs with counters, 21 needed it. The instruction starts, the lines and the perf records describe the
code with its updates (the update belongs to the line of the instruction after it); the counts are of the loop's own instructions.

**Agreement with callgrind.** `tests/ast/profile/jit_count.lua` (integer and float `for` loops, a nested loop with `break`,
`if`/`elseif`, `while` with float comparisons and a call of `jit_pow`, `repeat`, `//` and `%`) under
`valgrind --tool=callgrind --dump-instr=yes`, with `NFCAST_JIT_COUNT_INSTR=1`: every instruction of the four loops ran as often in
callgrind as its counter says (`tests/ast/jitcount_check.py`, run by `tests/ast/run.sh` when valgrind is installed). Unlike
`--profile-ir` there is no alignment padding to differ by: the encoder emits none.

**Cost.** The driver built with g++ -O2, best of five, the whole process (the loops are nearly all of it):

| program | JIT | JIT with counters | |
| --- | ---: | ---: | ---: |
| `jit_hot.lua` (a three-line loop, 200 million iterations) | 0.337 s | 0.682 s | 2.0x |
| a loop with `%` and an if/elseif chain (100 million) | 0.434 s | 0.680 s | 1.6x |
| a float loop (50 million) | 0.197 s | 0.197 s | 1.0x |
| a nested integer loop (100 million inner iterations) | 0.179 s | 0.246 s | 1.4x |

The cost is the counter's read-modify-write of memory: in a short loop the loop head's counter is incremented every iteration, a
dependency through memory, which bounds a loop that does little else; the float loop waits on its `addsd` chain, which hides it.
It is the same cost, for the same reason, as `--profile-ir`'s (docs/notes/profile-ir.md, "Cost").

**Limits.** The counters are plain adds, as the loops run on the thread that compiled them; two threads running one loop's code at
once could lose an update. A loop compiled before counting was switched on has no counters. Only the loops are counted: the
interpreter is not (`--profile-ir` counts it when it is built with it; a count build counts it by line).

### JIT tier-up: the loop's count asks the C tier for it

The JIT compiles a hot loop at once and cheaply; the C tier compiles it through the driver, which takes about a second, and its code
runs faster (1.3 to 3x on the loops below). With both on (`--jit` with the tier, and `TierOptions::osr`), the machine code counts its
own iterations and hands the loop over when the count reaches `TierOptions::jit_tierup` (1,000,000 by default;
`NFCAST_JIT_TIERUP=n`, 0 for never):

- At the top of the loop the code does `add qword [rbx + 8k], 1; cmp qword [rbx + 8k], threshold; jge stub` on a word of the frame's
  register file that the register allocator never takes. The count is kept on the `jit::Code` between entries, so a short inner loop
  entered many times counts all its iterations.
- The stub leaves like a guard miss, with the iteration about to run as the state: `jit::run` writes the live locals back and returns
  `kRunTierUp`, and the interpreter runs that iteration (`Stats::jit_tierups`). At that edge `tier_loop` makes the C tier's OSR request
  for the loop (once; it then counts the edges as it does for any loop).
- From then on the C tier's version is run first: when it is ready for the frame's types, it takes the loop over at the next edge the
  interpreter runs. Until then the machine code goes on running the loop and leaves once per threshold, where an asynchronous compile is
  polled. A loop the C tier will not have (it cannot lower it, or its version failed) gets a count that never reaches the threshold,
  and stays in machine code.

**Numbers.** The driver built with g++ -O2, best of three, whole process, with the C tier's cache warm (its compile is a cache hit):

| program | interpreter | C tier | JIT | JIT, then C (sync) | JIT, then C (async) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `jit_hot.lua`-like loop (200 million) | 8.16 s | 0.238 s | 0.311 s | 0.231 s | 0.234 s |
| `%` and an if/elseif chain (100 million) | 6.08 s | 0.175 s | 0.448 s | 0.162 s | 0.166 s |
| nested integer loop (100 million inner) | 2.42 s | 0.088 s | 0.125 s | 0.085 s | 0.081 s |
| float loop (50 million) | 1.71 s | 0.061 s | 0.204 s | 0.065 s | 0.071 s |

With the cache cold the compile itself is in the time (about 1.2 s here). Synchronous, the loop waits for it at the tier-up, as the C
tier alone does at its own OSR request; asynchronous, the machine code runs the loop meanwhile, so a short program costs what the JIT
alone does and a long one gains the C tier's speed:

| program | C tier (sync) | C tier (async) | JIT | JIT, then C (sync) | JIT, then C (async) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `jit_hot.lua`-like loop (200 million) | 1.58 s | 1.55 s | 0.31 s | 1.57 s | 0.40 s |
| `%` and an if/elseif chain (100 million) | 1.54 s | 1.55 s | 0.55 s | 1.72 s | 0.58 s |
| float loop (50 million) | 1.47 s | 1.39 s | 0.19 s | 1.48 s | 0.21 s |
| the first loop, 1.6 billion iterations | 3.20 s | 3.22 s | 3.30 s | 3.16 s | 2.64 s |

`tests/ast/run.sh` runs `jit_count.lua` with `NFCAST_JIT_TIERUP=100` (three of its loops are taken over by the C tier, with the same
output), without a C tier (each loop leaves once, then stays in machine code), with `NFCAST_JIT_TIERUP=0`, and in a count run
(`NFCAST_JIT_COUNT`: no tier-up, and the same file whatever the threshold; see "JIT counts").

## Bytecode

A Lua 5.4 binary chunk (`string.dump`, `luac`) runs on the same stack. `State::load` takes a chunk that starts with `\x1bLua` as a
binary chunk, so `ctx.eval` and the driver run a dump the way they run source. `tools/lua54bc/lua54_chunk.cpp` reads the chunk
(the lundump.c format of Lua 5.4.9). Each function of the chunk becomes an nfcast `Proto` whose body is a `BcBody` (in
`nfcast_bytecode.cpp`): a register machine over the frame that `call_closure` sets up for any script function. Calls, returns, tail
calls, the collector's safe points, tracebacks, `pcall` and the host functions are the AST's own; so are the values, the tables, the
closures and the slow paths of the operators (`arith_slow`, `index_slow`, `call_value`). It is one runtime, not a second.

The frame: registers `R0 .. maxstacksize-1` are the frame's slots, starting at `base`; the varargs sit above them, as the AST keeps
them.
The C++ stack: a script call costs the frame of `BcBody::exec` (the dispatch loop, small) and the frame of the instruction group that
makes the call (`op_call`); the groups are `__attribute__((noinline))` so that Path B, which inlines and gave the one big
function a frame of 7 KB, does not put every case on the stack of every call (at 1200 levels of recursion that overflowed the 8 MB
stack). `tests/ast/bytecode/` has the recursion checks that found it. A `CALL` or `VARARG` with several results leaves its end in a pointer that the next instruction reads (`mtop`); a call from
a vararg frame runs above the varargs, and a multiple-results write that would reach them moves them up, so `...` stays intact.

Captured registers: a register that a closure captures (`OP_CLOSURE`) holds a `Cell` in its slot (`T_CELL`), exactly as a captured
local of the AST does; reads and writes of that register go through the cell, and every closure that captures it shares it.
`OP_CLOSE`, and `RETURN` or `TAILCALL` with the k bit, give the value back to the register, so a loop iteration gets a fresh
variable (`for` loops, `while` loops with `break`, and `goto` out of a block all close, as Lua's compiler emits the instructions).

Arithmetic: the arithmetic instruction does the whole operation, metamethods included, and skips the `MMBIN` after it, which
Lua uses only when the fast path fails. The forms with an immediate or a constant take the operator, the operand and the order of
the metamethod's arguments from the `MMBINI` or `MMBINK` after them: Lua writes `a - 1` as `ADDI` with -1 and the `__sub` event (a float
less the constant 0 is computed as the addition it is, see "The language"), and
`2 * a` as `MULK` on `a` with the operands swapped (the flip bit).

Error messages name the variables as `ldebug.c` does (`getobjname`: a local from the debug information, a global, a field, an
upvalue, a method, a constant string), and report the line of the instruction from `lineinfo`. A stripped chunk has no names and
line -1, as in Lua.

The subset: every opcode of Lua 5.4.9 except `TBC` (a to-be-closed variable, `local x <close>`). A chunk with a `TBC` is refused at
load time with `refused: opcode TBC (a to-be-closed variable) is not supported by nfcast (chunk:line)`, before anything runs; the
AST refuses `<close>` in source the same way. The tier and the inliner do not apply to these functions (the tier skips a function
with a bytecode body; the inliner takes only the AST's block bodies), so a bytecode function is always run by the register machine.

Not covered: the verifier (a chunk is trusted as luac output is: a malformed one can crash the interpreter, as with Lua); `string.dump`
itself (the chunks come from the reference Lua; nfcast has no `string.dump`); the debug library; coroutines (the AST has none). The
base library's `load` takes a binary string too: it calls `State::load`, as `ctx.eval` does.

Tests: `tests/ast/run.sh` with `LUA` set dumps every program of `tests/ast/cases` and `tests/ast/bytecode/cases` with the reference
Lua 5.4.9 and runs each dump, plain, with forced collection and with the tier at threshold 1; the output must equal the `.out` of the
source. `tests/ast/bytecode/refuse.lua` checks the refusal, and `stack.lua` the stack access below.

## Bytecode stack access

A host function written in nfcast, or a script, can read and write the registers of the bytecode frame that called it, as a C
function reads the stack of its caller with `lua_index`. Three functions, `NativeFn`s in `nfcast.hpp`:

| Function | Meaning |
| --- | --- |
| `bc_stack_get(i)` | the value of register `i` (`stack_get(i)` when bound) |
| `bc_stack_set(i, v)` | stores `v` in register `i`; a captured register is written through its cell, so the closures see it |
| `bc_stack_top()` | the number of registers of the frame (its `maxstacksize`): the valid indices are `0 .. stack_top() - 1` |

`bc_bind_stack_access(S)` sets them as the globals `stack_get`, `stack_set` and `stack_top`; a host may register the `bc_stack_*`
natives under other names instead. The frame is the innermost script function (`State::cur`), which is the bytecode frame that
made the call when the native is called from a script (a `pcall` of the native is the same frame). Registers are numbered from 0 as
`luac -l` numbers them. The index is an integer (a float with an integer value too), checked against the frame: an index out of
range, a non-number and a missing argument are argument errors (`bad argument #1 to 'stack_get' (...)`), with the position of the
call when a script made it; a call from a function that is not a bytecode function (a source chunk, the host) is an error too.

Not covered: the varargs (they are not registers: use `...`); upvalues (not registers: the code reads them through its closure);
the caller's frames (only the innermost is reachable: the `lua_getlocal` of an outer frame is not provided); registers from the
frame's `maxstacksize` on, and the Lua top of a multiple-results sequence (`stack_top` is the frame size, not the top); no check that
a stored value fits what the code expects (there is no verifier, and the code is run as it is). Tests: `tests/ast/bytecode/stack.lua`
(reads and writes of parameters, locals and a captured local; the errors) and `stack_source.lua` (the source chunk has no bytecode
frame and gets the errors).

## SQLite bytecode

An SQL statement runs on the nfcast machine. SQLite prepares the statement as usual. Its program is the VDBE bytecode that `EXPLAIN` lists, and it becomes the body of an nfcast function (`SqlBody` in `nfcast_sqlvm.cpp`). Calling the function runs the program.

The function is an ordinary script function. It is a vararg `Proto` with chunk `sql`, so the tier and the inliner leave it alone. The rest is the AST's own:

- calls, `pcall`, errors and tracebacks
- the collector's safe points (after each row, and every 4096 instructions, where the interrupt flag is also checked)

It is one runtime, as with the Lua bytecode.

**The registers.** The program's registers (`Mem` cells `1 .. nMem`) are nfcast values on the nfcast stack, at `S.top`:

| SQL | nfcast |
| --- | --- |
| NULL | nil |
| a `MEM_Cleared` NULL | `false` |
| INTEGER | an integer |
| REAL | a float |
| TEXT | a string |
| BLOB | an `SqlBlob` host object |

Values that only SQLite's code may touch never enter the machine. These are aggregate contexts, subtypes, zero-blobs, `MEM_IntReal`, row sets and frames. An instruction of the machine that meets one goes to SQLite's code.

**The instructions.** The machine runs the common instructions itself, with the semantics of `vdbe.c` ported exactly. Some cases go to SQLite instead:

- a non-binary collation
- an affinity it does not apply
- an integer overflow
- a comparison of an integer with a float
- text where a number is expected

The machine runs these instructions:

- jumps, `Gosub`/`Return`, coroutines (`InitCoroutine`, `Yield`, `EndCoroutine`)
- constants and `Variable`
- `Move`/`Copy`/`SCopy`/`IntCopy`
- `ResultRow` and `Concat`
- arithmetic and bit operations
- comparisons and `ElseEq`
- `If`/`IfNot`/`IsNull`/`NotNull`, the counters (`IfPos`, `DecrJumpZero`, …)
- `Function` when the function is one written in nfcast (below)

**Instructions run by SQLite.** Every other instruction runs as SQLite's own code. This covers cursors, b-trees, records, sorting, aggregates, built-in functions and transactions.

`scripts/setup-sqlvm.sh` makes `nfcsqExec1`, a copy of `sqlite3VdbeExec` that returns to the machine between two instructions. It does this with textual edits of the amalgamation, each checked to apply exactly once. Three locals of the loop live from one instruction to the next (`iCompare`, `colCacheCtr`, `resetSchemaOnFault`), so they are kept in a struct between calls.

At the head of its loop, the copy asks the machine (`nfcsq_carry::cont`) whether to go on with the next instruction. The machine marks stale the registers the instruction just run wrote. If the next instruction is SQLite's too, it writes back the registers that instruction reads and says yes. So a run of SQLite's instructions is one call of the interpreter, which saves entering and leaving `sqlite3VdbeExec` (its set-up and its exit bookkeeping) at each one.

The shim `nfcast_sqlvm_shim.c` includes the edited amalgamation, so it sees SQLite's internals. It also describes each opcode: its kind for the machine, and the registers it reads and writes. Examples:

- `Column` reads the registers that `OpenPseudo` names.
- The seek instructions use their key range.
- `AggStep` writes the flag register of the `CollSeq` before it.

An unknown opcode reads and writes every register.

**Keeping SQLite's registers in step.** Each register has two flags:

- *dirty*: nfcast has the newer value.
- *stale*: SQLite's `aMem` has the newer value.

Before an instruction of SQLite's, the dirty registers it reads are written to `aMem`. After it, the registers it writes are marked stale and read again when the machine next needs them. Both sides always see the same values.

An instruction reads a few registers, so their flags are checked directly. The list of dirty registers serves only an instruction that reads every register: one the shim has no case for. Such an instruction is costly, because it writes back every dirty register and later reloads every register. So the shim describes every instruction a common program uses (a `Delete` without a case cost a recursive query a fifth of its time).

**A run.** `nfcsq_begin` and `nfcsq_end` do what `sqlite3Step` does around the interpreter:

- the db mutex
- the active-statement counts
- the interrupt flag
- `sqlite3_reset` at the end

An error halts the program as `abort_due_to_error` does. A statement whose schema changed before its first row is prepared again (`sqlite3Reprepare`) and restarted, up to 50 times. A statement that is already running raises "the statement is already running".

**SQL functions in the script.** `sql_create_function` (`db:func`) registers a script function with SQLite. SQLite calls it through a trampoline when it runs a statement itself. The machine calls it directly, with the registers as its arguments (`script_calls`).

**Triggers and foreign-key actions.** `OP_Program` runs a sub-program in a new frame of SQLite's (`VdbeFrame`: `p->aOp` and `p->aMem` become the frame's). The machine runs it whole with SQLite's code. While `p->pFrame` is not the frame the call started in, the copy goes on without asking the machine, until the frame's `OP_Halt` restores the program's frame. Frames work as they do in `sqlite3VdbeExec`, nested triggers included. Before `OP_Program`, every dirty register is written back, because the sub-program reads the program's registers through `OP_Param`. After it, every register is stale. Its instructions are counted in `sub_steps`. A count build sets `nfcsq_carry::sub`, which the copy calls before each of them, for their bytes.

**Refused.** These are refused at load time with `refused: ...`:

- an `EXPLAIN` statement
- a database not in UTF-8
- more than one statement in the SQL

`db:rows` falls back to `sqlite3_step` for a refused program.

**API and library.** The API is in `nfcast_sqlvm.hpp`: `sql_load`, `sql_run` (rows to a callback), `sql_stats`, `sql_listing` (each instruction with `nfcast` or `sqlite`), `sql_blob`, `sql_create_function`.

`open_sql` gives scripts the library `sql`:

- `sql.open`, `sql.blob`, `sql.stats`, `sql.listing`
- the database methods `exec`, `prepare`, `rows`, `func`, `close`

**Speed.** The bytecode is run, not compiled. `tests/ast/sqlvm/bench.cpp` times seven queries (200,000 rows, gcc back end, the best of 5 runs) and checks that the rows equal `sqlite3_step`'s:

- On scans with arithmetic and comparisons, the machine runs 25 to 45 % of the instructions and is 1.3 to 2.5 times slower than `sqlite3_step`. For example: `count(*)` with `%` and `>`, 12.4 against 5.1 ms; a recursive CTE of 300,000 steps, 92 against 37 ms.
- On a query that calls a script SQL function per row, it is faster (16 ms against 20 ms), because there is no `sqlite3_value` round trip.

Three changes took the machine from 1.4–3 times slower to these numbers:
- running consecutive SQLite instructions in one call;
- checking only the registers an instruction reads;
- describing `Delete` and the other cursor and counter instructions.

What remains is the crossing of each register between the two arrays: a `Column` result is read into nfcast, and a register nfcast wrote goes back before `MakeRecord`. This is the cost of keeping SQLite's cursors and records while running the rest in nfcast. Making the machine as fast as SQLite would take running `Column` and `MakeRecord` in nfcast, or compiling hot programs with the tier.

**Tests.** `tests/ast/sqlvm/run.sh` runs on Path B and gcc:

- `sqlvm_test.cpp` runs about 100 statements with `sqlite3_step` on one connection and on the machine on another. Their rows and errors must be equal, and so must every table after each statement that writes. Then it checks the counters, a schema change, the refusals, and errors from script functions. It runs plain and with `NFCAST_GC_STRESS=1`.
- The `sql` library scripts in `tests/ast/sqlvm/cases` must print their `.out`.

The script is not in CI, which is like `tests/sqlite`: the first Path B build of SQLite takes about 5 minutes.

## Verification

- `tests/ast/cases/*.lua`: sixteen programs (arithmetic and number formatting, strings and patterns, tables, closures,
  metatables, errors and their messages, control flow, algorithms, garbage-heavy code, proper tail calls (`tail_calls`), numeric
  kernels, `tier_kernels`, `tier_osr`: loops taken over in the middle of a call (see below), and `tail_loop`: a million-deep self
  tail recursion as a kernel (integer and float accumulators, arguments that swap, a tail call that changes a type, a loop that calls
  one each time), depth counted only by the calls that are not tail calls, mutual recursion (a million steps, and a deep chain whose
  last step divides by zero, and a chain with calls that count depth past the limit, compared with the interpreter's `stack overflow`),
  and the errors inside deep tail recursions) and, for the inlining, thirteen more named
  `inline_*` (argument adjustment and the order of evaluation; parameter substitution (`inline_subst`: locals, constants and
  expressions as arguments, a parameter assigned, the same local twice, side effects between pure arguments, a boxed local and
  an upvalue the callee changes, error messages that name the callee's parameter, chains four deep, recursion, methods, a site
  that meets another function afterwards, fewer and more arguments than parameters); loops and multiple assignment
  (`inline_loops`: numeric, float, while, repeat, generic and nested loops, `break`, `return` from inside, errors with their
  lines and levels inside loops, swaps and multiple assignment to locals, fields, indexes, upvalues and globals, loops that
  allocate, recursion through a loop, methods); sites that meet other functions (`inline_retry`: long runs of one function and
  then another, alternation at every call, a native or `__call` in between, methods replaced in the class or shadowed with
  arguments, extra arguments that the first callee does not read and the next does); errors raised inside inlined bodies: message, position, variable
  names, `error` levels 0 to 3, error values that are not strings, `pcall` inside and outside, a callee from another chunk, natives
  called with bad arguments; a callee that is assigned again after its site was rewritten, a closure of the same function with
  other upvalues, a native or a `__call` table or nil in its place, methods replaced in the class or shadowed in the instance;
  upvalues read and written; arguments of every type, with metamethods; recursion, mutual recursion, runaway recursion and a deep
  legal one; chains of calls deeper than the inliner goes; methods, inheritance, receivers of different classes at one site;
  bodies with locals, `if` chains, assignments, no result and several; allocation for the collector). Each `.out` file next to
  them is the output of a real Lua 5.4.9 (`tests/ast/regen.sh`, built from the pin of `setup-poly-lua.sh`), and
  `tests/ast/run.sh` requires the same stdout from nfcast on both back ends, with inlining as it is by default, with a site
  rewritten as soon as it is used twice (`NFCAST_INLINE_WARM=1`) and with inlining off (`NFCAST_INLINE=0`); and with the tier on
  and every function compiled at its first call (`NFCAST_TIER=sync`, `NFCAST_TIER_THRESHOLD=1`), normally and with early
  inlining, and with the tier compiling in the background (`NFCAST_TIER=async`): 29 programs, 6 runs each, per back end. The
  collector's forced stress (`NFCAST_GC_STRESS=1`) is no longer in this script (it is slow; `engine.cpp` and `tier.cpp` still run
  it on their own checks). Two of the first programs had a syntax error in my
  first version and compared equal because *both* implementations refused them: the check also requires that the reference run
  succeeds (`regen.sh` and the helper that wrote the `inline_*` outputs refuse a reference that fails or prints to stderr). Thirteen of the 29 programs are `inline_*`.
- `tests/ast/engine.cpp`: 194 checks through the C++ API (13 of them for the operators that read their operands in place) (the specialization counters, the collector, host objects, errors, the
  state of the interpreter after errors, pins) and, for the inlining, with `State::stats`: a loop of calls rewrites its site once
  and runs the rest inlined (97 of 100 calls with the default count, 98 with `inline_warm = 1`), a state with inlining off or
  `inline_warm = 0` inlines nothing; the guard fails once when the global is assigned again (to another function: the site is inlined again for it and runs every
  call inlined from then on; to a native or nil: the site is the generic call for good); a site that alternates between two
  functions at 200 calls is rewritten a bounded number of times (four to seven rewrites in all, not a hundred); closures of one function with other upvalues do not fail it; three sites
  that send integers, floats and strings to one helper take about 100 slow paths with inlining and at least 295 without
  (the shared tree goes generic); methods (a getter, an instance that shadows it); numeric, `while`, `repeat` and generic loops
  with `break` and multiple assignment (locals, a field and an index) are inlined, varargs are declined and counted, closures
  too, a body over the size limit too; `State::stats.inline_substituted` counts the substituted arguments (a local and a
  constant yes; an assigned parameter, a local with a loop in the body, a boxed local and a global no) and the errors raised through
  a substituted parameter carry its name and the callee's line; with the tier on, a callee with a loop is declined and a
  loop-free one is inlined; a chunk with 3500 sites of a three-node function
  inlines about 2700 of them and declines the rest (the limit on the clones one function takes), with the same result; recursion
  inlines a few levels and the depth limit gives the same number of nested calls with and without inlining; the
  error raised three calls deep has the same message and the same traceback (four entries, with the lines and the names) with
  inlining off, on, and with every site rewritten as early as possible, in which case the error is raised inside three inlined
  bodies; the host calling back into the script from inside an inlined body and an error coming back through the inlined frames
  (the state of the interpreter after it); the collector at every safe point over bodies that allocate; a callee dropped by the
  program while a caller holds a rewritten site.
- `tests/ast/fuzz.sh` (not in CI): random programs, a few hundred seeds of each kind: arithmetic, bitwise, comparison,
  concatenation and logic over integers, floats, strings and other values, calls of `find`, `match`, `gsub`, `gmatch` with
  random patterns, and (`fuzz/gen_inl.rb`) random small helper functions and methods of two classes called from random
  expressions, each expression run over ten tuples of argument values and three receivers so that the sites are hot when the
  types change; since the second inlining the helpers and methods also have loops (numeric, float, `while`, `repeat`, `break`,
  `return` from inside, `ipairs`), multiple assignment (swapped parameters, fields, an upvalue), assigned parameters, and some
  expressions call through a list of helpers indexed by the argument tuple, so the callee of a site changes (the guard, the
  retries); the helper programs run with the default count, with `NFCAST_INLINE_WARM=1` and with inlining off. Equal output
  to the reference, error messages and their positions included, after fixing what it found: float modulo with two negative
  operands (`-2 % -2^63`), string operands of bitwise operators (an error in 5.4), and where Lua's error messages carry a variable
  name. 300 seeds of each kind (the helper kind three times) ran without a mismatch for the inlining. After the second inlining 200 seeds of each kind ran without a mismatch on the gcc back end (the first run of the new generator found 12 programs that
  differed, all one bug: the arguments of a call that the first callee did not read, extra ones that were never stored, were not
  put back when the site met a callee that reads them).
- The same programs under AddressSanitizer and UBSan with the collector at every safe point; the poly host under valgrind
  (the only leaks reported are the `ClassInfo` records of the core, which are never freed by design). A first version of
  `HostObject` converted the pointer to its collector header with `reinterpret_cast`, wrong for a class with a vtable; the
  engine test of host objects found it (the object was freed while a global still held it).
- Mutation checks on scratch copies: not marking the constants of nested functions, a `pcall` that restores nothing after an error,
  a table constructor that does not root its table, and an array part that does not take in keys waiting in the hash part each
  fail the checks written for them (the engine test or the stress runs of the programs). Removing the part of `pcall` that
  restores the native-call context changes nothing observable: the enclosing native call restores it anyway.
- Inlining under AddressSanitizer, UBSan and LeakSanitizer (g++ -O1): the engine test and every program in every
  configuration above, clean.
- Mutation checks of the second inlining (substitution, plans, loops, retries), on scratch copies against the engine test and
  the inline programs (default count and `NFCAST_INLINE_WARM=1`, collector stress on the second): 16 mutants, 13 caught. Caught:
  the parameter-written bit not recorded (engine); the values of substituted arguments not put back when the guard fails, for a
  call site and for a method site (`inline_subst`, `inline_retry`, `inline_redefine`, engine; the method one only by an
  `inline_retry` section written for it); the same for extra arguments that were never stored (`inline_retry`, which the fuzzer
  found first: a method site inlined for a one-parameter function and then meeting a two-parameter one read a stale slot); no check
  for a boxed local as an argument (nine programs); substitution in bodies with loops (engine); no cap on the retries
  (engine); the arguments not rooted while a later one is evaluated (`inline_subst`, `inline_types`, `inline_gc`);
  a multiple assignment to a parameter, and an assignment to one, that do not count as writes (engine, `inline_loops`,
  `inline_args`, `inline_stmts`); the `up` count of the substituted node off by one (nearly every inline program); no refusal of
  loops when the tier is on (engine). Survivors, all equivalent: the loop variable and the declarations that do not record a
  write (they cannot be on a parameter's slot, and bodies with loops are never substituted), and the line that sends calls with an
  expanding last argument past the plan (the plan only substitutes arguments that a real call also reads from a slot, and
  `place_args` falls back to `push_args` itself).
- The same inlining with the temporary check `S.cur == &caller` in the frame of an inlined call (the substituted nodes read the
  caller through `prev`), run over all programs in the eight host configurations, the engine test and 100 fuzz seeds of each
  kind: never false. It is removed again; nothing in the engine (no coroutines) makes a frame run with another `S.cur`.
- Mutation checks of the inlining, on scratch copies, each against the engine test and every program (inlining by default and
  as early as possible, the collector at its default and at every safe point, built with the sanitizers): a guard that does not compare the function
  (fails the engine checks and `inline_redefine`, `inline_methods`); an inlined body that does not link its frame into
  `State::cur` (fails the traceback checks and six programs); no nil-fill of missing arguments (fails `inline_args` and, for the
  locals only, the programs under the collector at every safe point, which then reads garbage); the call-site line not set before
  the body runs (fails `inline_recursion`, the one program where the line of a level-2 error differs); no depth count (fails the
  state checks and the runaway recursion); an expression body that returns its first value instead of all (fails `inline_nested`
  and `inline_errors`); no limit on the clones one function takes (fails the engine check for it). Two mutations are **not**
  caught by anything: not adding the clone's strings to the owner's constants, and allocating the nodes that clones create in the arena of the
  callee instead of the owner's (`owner_proto`). Both are properties that nothing can observe while a clone can run (the callee's
  closure is on the stack, its constants are marked, its arena is alive), and are kept as defences, not as tested behaviour.
- `tests/poly/run.sh`: the shared suite (117 checks per language) passes for `"ast"` on both back ends, and in the same
  `Context` as Ruby, Lua, Python and JavaScript (884 checks in all); `POLY_LANGS=ast tests/poly/run.sh` (146 checks) also passes
  with the inlining and the tier compiled in, on both back ends.
- `tests/ast/cases/tier_osr.lua` (its output is a real Lua's, like the others): at threshold 1 every loop is compiled at its first
  iteration boundary and the rest of it runs as native code. Main-chunk loops over integer, float, boolean and either-kind locals
  (a sum that becomes a float only in the loop, one that stays an integer), `while` and `repeat` with `break`, steps and directions,
  float limits, the ends of the integer range, nested loops, kernels called from the loop through upvalues, globals and locals
  (also a local that is a recursive function, so lives in a cell), a global rebound between loops, functions called once with a
  `return` inside the loop (an integer, a float or an either-kind result, no value, a function with two kinds of `return`), the locals
  after the loop and the ones it does not touch, loops that fail half way (`//` and `%` by zero, a bitwise operation on a float, a
  runaway recursion, an error in a callee after an assignment of an upvalue: the message and line are the interpreter's), the line of an
  error after a loop that was taken over, loops that are not kernels, other types of the locals the next time, locals that closures
  capture (integer, float, both kinds, boolean), kernels that assign upvalues (also several at once, both kinds, a boolean, a float
  that is assigned an integer), and one variable reached in two ways while it is assigned. The counters of a run in the four
  configurations: 46 loops taken over, 7 left to the interpreter by a guard or an abandoned run, 10 that cannot be compiled.
- `tests/ast/tier.cpp`: 347 checks of the tier through the C++ API, with the nfcxx driver of the build. The first compile and
  its counters; a float argument to an integer kernel (a bailout, later a second version); recursion; a self tail call as a loop (a
  million deep in one entry with no abandoned run, an error inside it abandoned and then the interpreter's, `return (f(n))` against
  `return f(n)` at the depth limit); mutual tail recursion as jumps (a million deep in one entry, with the counters; an accumulator
  that is a number of either kind passed along the chain; float arguments; an error at the end of a chain, the interpreter's message;
  calls that count depth inside a chain, within and past the limit); mutual recursion; numeric
  upvalues and globals that change their value and their type; numbers of either kind (accumulators that start as an integer,
  results and parameters of either kind, bitwise operators, `//` and `%` and comparisons around 2^53 on them, a call made while a
  variable still had the type it was later widened from); a function rebound after it was compiled (a local, a global,
  closures of one function with different upvalues); 54 programs run in a State without the tier and in one with it at
  threshold 1, which must print the same text, errors included (integer wraparound, `//` and `%` by zero with the line of the
  error, loops with every kind of bound, integer against float comparisons, shifts, NaN made from constants, recursion at and beyond
  the depth limit, ineligible shapes); the traceback of an error raised by the re-run; loops counting towards the threshold;
  functions that are not kernels; the limit of four versions; operands that can fail keeping their order (a check that would hang
  otherwise); the collector at every safe point; the second `State` finding the code in the cache (no driver run); a driver that does not
  exist, that exits 1, that makes nothing, and a damaged cache file; asynchronous compiles (with fewer jobs than compiles, and a
  `State` destroyed while one runs); a host that ignores `SIGCHLD`. The checks above run with the on-stack replacement of loops off
  (`TierOptions::osr = false`), so that what they count is the functions; two sections of their own turn it on. The first: a loop
  of a main chunk or of a function that is called once taken over after 100 iterations (`tier_osr_runs`, no whole function compiled);
  a main chunk with 150 locals (the stack guard must not count its frame: that bug was in the first version, found by the
  program above, not by a check); float loops, loops that count down, a return from inside a loop; 20 programs run with and without
  the tier that must print the same (the locals after the loop, kinds of numbers, wraparound, the ends of the integers, nested
  loops, tables and closures and native calls in the loop, errors in the loop); a division by zero half way (one abandoned run,
  `tier_osr_bailouts == 1`, then the same loop without the error runs); a loop that is abandoned is not tried at every iteration and one
  that always is, is given up (at most 12 bailouts in 40 runs of 100 iterations); another version for other types of the locals; a
  global that changes type; a rebound callee; the option that turns it off; a function whose loop is taken over at its entry the
  second time (a function that is not a kernel as a whole, a call with 0 iterations, one with 1); the collector at every safe
  point; asynchronous compiles (including two chunks with the same loop being built at once, which broke the files of the builds
  before the sequence number); a vararg chunk. The second: kernels that assign upvalues (one, both kinds, several at once,
  an error after assignments, a recursion that assigns, a runaway recursion that assigns, a boolean, a number that becomes a boolean,
  an assigned cell reached by two functions, two counters from one factory, a global assigned by a kernel, which stays interpreted);
  loops over captured locals (through the cell: the loop runs as native code, with the alias of an assigned cell the guard fails and
  the interpreter runs it), local functions as callees (also one that is a cell, one that is another function the next time, one
  assigned in the loop, a number, a native function).
- `tests/ast/fuzz_tier.sh` (by hand): random numeric kernels (`fuzz/gen_kernel.rb`: integer, float, boolean and "number of either kind" locals, parameters and results, every
  operator, `if` / `while` / `repeat` / `for`, `break`, upvalues and globals that change type between calls, calls between functions,
  recursion, functions without a result, wrong and missing arguments) run by a real Lua 5.4.9 and by nfcast with every function
  compiled at its first call, output and error messages compared. On the final code: 24 seeds of 10 functions on the gcc back end (321 functions compiled, 1251 calls ran as native code) and 25 seeds on qbe (268 and 1224), no mismatch. It also found two differences between the engine and
  Lua that have nothing to do with the tier (a float `for` loop whose start is NaN runs its body once in Lua and not at all; an
  integer loop with a NaN limit and a negative step counts down to `math.mininteger` in Lua): both are fixed since, and the generator
  only stays away from a computed limit in a loop that counts down (it would run to the smallest integer). Since the on-stack replacement and the assignments of upvalues the generator also makes kernels that
  assign the chunk's upvalues (also two at once) and prints the upvalues and globals after each call, and "segments": functions that are
  not kernels as a whole (they make a table), with locals of the four types, one that a closure captures, a local function, and
  random loops (every kind, with `break` and `return`) that read and assign them, called three times with changing arguments and
  free variables, so that only the loops are compiled. Result: 40 seeds of 8 functions on gcc (488 functions and loops compiled, 1846 calls and 121 loops ran as native code) and 40 on qbe (504; 1845; 473), no mismatch.
  The generator also ends about half of the recursive functions with a tail call of themselves (`return k(d - 1, ...)`, a loop in the
  tier). After that change, `NFCXX_BACKEND=gcc tests/ast/fuzz_tier.sh 15 8 5`: 15 seeds of 8 functions, no mismatch (167 functions and
  loops compiled, 617 calls and 59 loops ran as native code); `NFCXX_BACKEND=qbe` with the same arguments: the same counts and no mismatch.
- The tier test, the engine test and the programs of `tests/ast/cases` with the tier at threshold 1 and the collector stress, under
  AddressSanitizer and UBSan (host g++ for the engine, nfcxx for the generated code): no report (rerun after the on-stack replacement: engine test, tier test with 315 checks, and the tier cases, clean).
- Mutation checks on scratch copies of `nfcast_tier.cpp`: 21 mutants, each breaking one guard or one rule (the check of the callee, of the argument types, of the types of the free variables; the integer `//` by zero left to the interpreter; the depth limit; a `for` step of zero; the exact comparison of an integer with a float, in the generated code and in the shared header, for `<`, `<=` and `==` and for each order of the operands; the order in which a multiple assignment stores; the number type's zero divisor, conversion for bitwise operators, `>`, widening and result kind; the instances that widened types leave behind). The tier test fails for 20 of them (one by running into its `alarm`), and the golden kernels program differs for 13; the mutant of the equality of an integer and a float of either kind passed at first, which is why the test now has a grid of every comparison around 2^53 and 2^63 on such numbers. The one it does not notice: the hoisting of operands that can fail into temporaries is not needed by this toolchain, which evaluates operands left to right, so removing it changes nothing here; the check that would hang without it only has teeth on a C compiler that evaluates the other way.
- Mutation checks of the on-stack replacement and of the assignments of upvalues, on scratch copies of `nfcast_tier.cpp` (and `nfcast_nodes.cpp`),
  20 mutants, each against `tier_osr.lua` and `tier_kernels.lua` at threshold 1 (with and without the collector stress) or the checks of
  `tier.cpp`: the types of the live locals not compared when a version is chosen; the check that an assigned cell is reached in one
  place only; the copy-back of the assigned upvalues; the kind of a number of either kind written back to a local, and the kind with
  which a float upvalue comes in; an abandoned run treated as a success; the count of a `for` loop off by one, and the next value of a
  float loop not advanced (in `nfcast_nodes.cpp`); the returned value dropped; a `return` that does not write the locals back; a captured
  local written back to the frame instead of its cell; a callee that is not checked; a callee in a cell not looked through (the
  program prints the same, only a count of `tier.cpp` notices); the types of the live locals not looked at; the order in which a multiple
  assignment stores to an upvalue; a loop that is abandoned and tried again at every iteration, and one whose guard keeps failing and
  is never given up; the stack guard counting the frame of the loop's own function; two builds of the same code in one `State` sharing their
  files. Several passed at first and led to a test: `tier_osr.lua` had no loop whose numbers become floats only late (the
  type decided at the handover is the integer one), none entered twice with other types of the locals in a function that is not
  compiled as a whole (the whole-function version took the later calls), no upvalue that is a float at entry and an integer later
  (the first call overwrote the garbage), no multiple assignment of one upvalue twice, none that returns from a loop while a closure holds
  the cell (found by review, not by a mutant: the first version wrote the locals back only when the loop ended, not at a `return`), and `tier.cpp` did not check `tier_failed` after the asynchronous section. The one a program cannot see (a callee in a cell
  not looked through just makes the loop run in the interpreter) is a count in `tier.cpp`.
- `tests/eval/run.sh` passes with nfceval built on `nfceval_build.hpp`, `tests/poly/run.sh` with `POLY_LANGS=ast` too, both back ends.

## Stats

`State::stats` (`struct Stats` in `nfcast.hpp`) holds the counters of each part of the engine; the sections above name theirs.
`tests/ast/driver --stats` prints them to stderr after a run.

The compute count is `node_evals`: the number of node evaluations of the interpreter (the input of the profiler's compute
counts, `docs/notes/profiler.md`, "Next steps", item 3).

- What is counted: one per call of a node's `eval`, `evalMulti` or `exec` made by the interpreter, at the first line of that
  method (`count_node`, `nfcast_impl.hpp`). A statement run through a block's `exec` counts once, and a node whose `eval` only calls
  its own `exec` counts once. The operands of a generic or profiling arithmetic node are dispatched, so they count; a specialized
  arithmetic or comparison node reads a local or a constant operand in place, so that operand counts nothing.
- What is not: machine instructions, time, or allocation. What the tier or the JIT runs as native code evaluates no nodes and counts
  nothing; a loop or call they hand back to the interpreter counts from there.
- Build: compiled in only with `-DNFCAST_COUNT_NODES` (`count_node`, `nfcast_impl.hpp`, is empty otherwise). The default build has
  no check and no increment, so `node_evals` is 0 there. A count build is the whole engine compiled with the define.
- By line as well: "Counts per line" below.
- Check: `tests/ast/counts/loop.lua` makes 28 evaluations in a count build (the file works them out line by line: the first two
  iterations of `s = s + i` are still recording their operands, so their operands are dispatched; the last three run the specialized
  node). `tests/ast/run.sh` builds the count driver (`$out/count/driver`), checks the 28, and checks that the default driver says 0.
- Overhead, measured with cachegrind (`--cache-sim=no`, instructions executed; deterministic, unlike the wall clock on the test VM).
  `intloop` with 300,000 iterations ten times:

| Build | Instructions | Over origin/main |
| --- | ---: | ---: |
| origin/main (no counter code) | 772.5 M | |
| default build (counter compiled out) | 772.5 M | 0.0% |
| count build (`-DNFCAST_COUNT_NODES`) | 796.5 M | +3.1% |

`fib(20)`: 15.24 M for origin/main and the default build, 15.55 M for the count build (+2.0%).

An earlier version checked a runtime switch in every node; that cost +5.4% with the switch off, which is why the count is now
compiled in only on request.

### Counts per line

`NFCAST_COUNT_LINES=FILE` in a count build writes, at exit, how often each source line ran and how many bytes it moved, in
callgrind's format (`positions: line`, the events of a `--profile-ir` file with bytes), a function per script function. `callgrind_annotate`, KCachegrind and `tools/prof/prof2sql.c` read it, so
`tools/prof/complexity.c` can say how each line grows with the input (docs/notes/profiler-model.md, "Growth with the input size"):

```
for n in 500 1000 2000 4000 8000; do
  NFCAST_COUNT_LINES=$n.cg driver prog$n.lua && prof2sql $n.cg runs.db --size $n
done
complexity runs.db
```

- The unit depends on the interpreter, so do not mix or compare the two. The AST interpreter counts node evaluations (the lines
  add up to `node_evals`). The bytecode interpreter counts instructions dispatched (an `MMBIN` that the arithmetic before it skips
  is not one).
- What the C tier and the JIT run as native code counts nothing by itself, so while `NFCAST_COUNT_LINES` is set neither takes
  work over (whatever `NFCAST_TIER` and `--jit` say): the file holds the whole run. The growth of a line belongs to the program,
  not to the interpreter that runs it. Each can be asked to take part, with code that counts: the JIT by `NFCAST_JIT_COUNT`, the C
  tier by `NFCAST_TIER_COUNT=1`, both below.
- Bytes (`Dlb` read, `Dsb` written) are what the script reaches in tables, strings and `string.buffer`/ffi buffers, not what the
  interpreter's machine code moves: 16 for a table value (a global, a field and a method looked up among them), a string's
  length. Locals and registers count nothing. A built-in counts the sizes it was given: the elements `table.insert`, `remove`,
  `move`, `unpack` and `concat` shift or read; `table.sort`'s reads, writes and merge steps (so n log n); the bytes a `string`
  function or `..` reads and builds.
- A table growing counts what it copies: an array resize reads and writes the elements it had (16 each); a rehash reads every old
  hash node and writes the live ones (32 each); a key that moves from the hash part into the array is 16 read and written.
  Zeroing the new memory counts nothing, as creating a table or a buffer does not. The bytes go to the line that stored.
- `next`, `pairs` and `for k, v in next, t`: an entry handed out is 32 bytes read, an empty slot passed (array or hash) 16. A
  whole walk therefore grows with the table's capacity, not only with its entries.
- `find`, `match`, `gmatch` and `gsub` count the subject bytes the matcher reads, again each time it backtracks over them or tries
  the next start (so `find("aaaa", "a*b")` is quadratic here too); `%b` what it scans, `%f` the two bytes at its place, a back
  reference the length it compares. `gsub` adds the bytes it copies and writes its result. A plain `find` reads the subject up to
  the match.
- `ffi`: the C strings passed (read) and returned (read and written), `ffi.string`, and `ffi.buffer(s)`. What the C function
  itself reads and writes is not known.
- A built-in's bytes go to the line that was running when it was called (of a call spread over lines, that of its last argument);
  an iterator's to the line of its `for`.
- Native functions and host objects of the embedding program count what they report: `State::report_bytes(read, written)`
  (`nfcast.hpp`), charged as a built-in's bytes are, to the line that called the native or used the object (also after it called
  back into the script). The engine cannot tell what they read (a string passed to one may never be looked at), so it guesses
  nothing for them. The call does nothing in a build without `NFCAST_COUNT_NODES`, and when no script is running.

  ```cpp
  void consume(State& S, Args a, Rets&, Native&) {  // reads its string whole
    if (a.n > 0 && a.v[0].t == T_STR) S.report_bytes(a.v[0].s()->len, 0);
  }
  ```

- Not counted: `#`, `print`, the lookups probing a hash table, what a native or a host object does not report, the pieces a
  metamethod works on by itself (its own lines count). `Ir` still counts a built-in call as the one node or instruction it is: its work shows in the
  bytes.
- `tests/ast/counts/stores.lua` with `stores.py` checks the stores of globals (`X = 1`, `function f() end`) and of assignments
  with several targets (`t.a, t.b = 1, 2`): the same figures from both interpreters.
- The counters are plain adds: two threads running one line at once can lose an update.
- `tests/ast/counts/guest.cpp` with `guest.py` checks what a host reports.
- `tests/ast/counts/lines.lua`, `bytes.lua` and `grow.lua` with `lines.py` check both (`tests/ast/run.sh`; the bytecode half needs `LUA`). Cost over a count
  build without the lines: +31% instructions on a loop of `s = s + i`, +16% on `fib(20)` (cachegrind, gcc back end).

#### With the JIT

A count build with both `NFCAST_COUNT_LINES` and `NFCAST_JIT_COUNT` set (and the JIT on: `--jit`, the tier on) is a merged run:
the JIT takes loops over, and the `NFCAST_COUNT_LINES` file still describes the whole run.

- `Dlb` and `Dsb` are each line's bytes, the same as in a run with no tier: the loops' own accesses are added to the lines the
  interpreter counted. What the machine code leaves to the interpreter is counted by the interpreter alone, table growth
  included, and what both would count is taken off once (the accesses of a unit made before the code left it, those of a
  statement before a call that returned another kind, the global a call reads).
- `Ir` is what the interpreter did: the iterations before the takeover, loops the JIT refuses, called functions, the parts left
  to it. It is not the whole run's. Calls from machine code are not inlined, so a callee's node evaluations can differ from a
  run with no JIT.
- The loops' machine instructions are a separate event, `Mi` (the `Ir` of the `NFCAST_JIT_COUNT` file). `Ir` counts node
  evaluations and `Mi` instructions: they are never added. `prof2sql` stores `Mi` as `ir_lines.jit_instructions`, and
  `complexity` fits it in a table of its own, saying that `instructions` is the interpreter's part only.
- A loop is left to the interpreter, and so counted whole there, when the merged run could not tell which accesses the code had
  made at one of its exits: after the second operand of `and` or `or`, or a `?:` whose two values access different things, with
  an exit later in the same condition or statement. Such a loop runs as machine code in a run that is not merged.
- The `NFCAST_JIT_COUNT` file is still written, and is the loops only.
- `tests/ast/counts/merged.lua` with `merged.py`, and `jitbytes.lua`, check the bytes against the run with no tier line by line.

#### The C tier

The C tier stays off in a count run unless it is asked in: `NFCAST_TIER_COUNT=1` beside `NFCAST_COUNT_LINES`, in a count build, with
the tier on (`NFCAST_TIER=sync` or `async`). The point is speed, not other figures: `for i = 1, n do if i % 3 == 0 then s = s + K else
s = s + 1 end end` took 0.7 to 0.9 s for 200 million iterations, where the interpreter took 0.73 s for 20 million (the same compiled
code without counts: 0.11 to 0.14 s; gcc back end, one run each).

- `Dlb` and `Dsb` are each line's bytes, exactly those of a run with no tier. A kernel has no tables, strings or global stores, so all
  it can move is the globals it reads: 16 for a value and 16 for the function a call names. Locals and upvalues are free, compiled
  or not. There is no `Dsb` to count.
- `Ir` stays the interpreter's node evaluations and leaves out what ran compiled; the file says so in a `desc:` line, which
  `callgrind_annotate` prints. There is no instruction count per line to give (the C++ compiler decides what each line becomes).
- `Ci` is the compiled code's own unit, an event of its own: an iteration of a loop, at the loop's line, and an entry of a function
  (a tail call is one), at its first line. It is never added to `Ir`. `prof2sql` stores it as `ir_lines.tier_passes`, and `complexity`
  fits it in a table of its own.
- How it is counted. The lowering gives every global read, loop and function a **count site**, and one helper of the generator
  (`Gen::tick`) writes `++cx->fv[k].i` where the program evaluates it, on words that follow the unit's free variables in the
  array the engine fills at entry. A read with a site is an operand with a side effect to the generator, which already keeps
  those in order, in their branch, and never drops them. The engine zeroes the words at entry (`bind`) and adds them to the lines
  only when the run has ended (`commit`, where the assigned upvalues are written back).
- **An abandoned run** therefore leaves nothing, and the interpreter that redoes the call, or goes on with the loop from the
  iteration it was taken over at, counts it once. A `return` or `break` out of a loop that was taken over ends the run like any other.
  Callees are functions of the same unit with sites of their own, charged to their own lines, whether the interpreter would have
  inlined them or not.
- **What it refuses**: a function or loop that calls a native with a tier signature. What a native reports (`State::report_bytes`) goes
  to the line the interpreter ran last, which depends on how its nodes have specialized, and a native that ends the process would
  lose the counts of the run it was called from. It stays interpreted, and `tier_state` / `tier_loops` say `... a native, in a count run`.
  With natives out, a compiled run ends only by returning or by being abandoned. Loops that touch tables are not kernels in any run, so a
  table's growth is always counted by the interpreter.
- The cache key of a count run differs (also for a unit with no site), so no shared object is common to count runs and others.
  Without the switch the generated text and the keys are what they were.
- With `NFCAST_JIT_COUNT` and `--jit` as well, the JIT has the loops it accepts and the C tier the functions and the other loops; the file
  has `Mi` and `Ci`. There is no tier-up. `NFCAST_JIT_COUNT` without `NFCAST_COUNT_LINES` still keeps the C tier out: its file is of the
  JIT's loops only.
- `tests/ast/counts/tier.lua` with `tier.py`, and `guest.cpp`, check the figures (`tests/ast/run.sh`).

#### The SQL machine

A statement run on nfcast ("SQLite bytecode" below) has no source lines, so its counts are per instruction:

- The file is `sql`, the function `OPCODE SQL` (the statement on one line, cut at 80 bytes with a hash of the whole), and the
  line the instruction's address as `EXPLAIN` and `sql.listing` give it plus one (callgrind's line 0 means unknown).
  `complexity` prints such a row as `sql:13 Column SELECT ...`. Keep the SQL text the same across sizes (bind parameters), or the
  rows of two runs do not match. A schema change that prepares a statement again can put another instruction at an address: it
  then has a row of its own, or shares one with the old program's same opcode.
- `Ir` is the instructions dispatched, whether nfcast or SQLite's code ran them. The instructions of a trigger's or a foreign key
  action's sub-program are those of the `Program` that entered it, and so are their bytes. So a statement's lines add up to
  `native + generic + sub_steps` of `sql.stats`.
- Bytes are column, record and key data, with the size of a value its length (text, blob) or 8 (a number), and 0 for NULL. They are
  what an instruction is given or hands back, not what SQLite's b-tree or sorter touches to do it:

| Instruction | Read | Written |
| --- | --- | --- |
| `Column` | the value (not for `typeof` and `octet_length`, which do not read it) | |
| `Rowid`, `IdxRowid` | 8 | |
| `RowData`, `SorterData` | the record | |
| `SeekRowid`, `NotExists` | the rowid | |
| `SeekGE`, `SeekGT`, `SeekLE`, `SeekLT`, `IdxGE`, `IdxGT`, `IdxLE`, `IdxLT` | the key's values | |
| `Found`, `NotFound`, `NoConflict`, `IfNoHope` (when it searches) | the key's values, or the record that is the key | |
| `SorterCompare` | the record it is given | |
| `Function`, `PureFunc`, `AggStep`, `AggInverse` | the arguments, for the built-ins below | |
| `IdxDelete` | the key's values | |
| `Delete` | | the record removed, and its rowid (not for a `WITHOUT ROWID` table or an index) |
| `Insert` | | the record and the rowid |
| `IdxInsert`, `SorterInsert` | | the record |
| `ResultRow` | | the values handed out (and what the array of rows copies as it grows) |

- Built-in functions whose reading is known count their arguments: `upper`, `lower`, `hex`, `quote`, `concat`, `sum`, `total`,
  `avg` all of them; `group_concat` and `string_agg` the value, not the separator; `concat_ws` the values; `replace` the subject;
  `length` a text (a blob's size is known without reading it). Their results go to registers and count where they leave
  (`ResultRow`, `Insert`). Every other function counts nothing: one that stops early (`substr`, `trim`, `instr`, `like`, `glob`,
  `min`, `max`), one that does not look (`count`, `typeof`), the rest (`printf`, JSON, date functions), and functions the
  application registered (a script function's own lines count).
- Registers are free, as locals are: `MakeRecord`, `Concat`, the arithmetic and the comparisons count none. Not counted either,
  because no size can be had without guessing: what the b-tree reads to find a key (a seek is O(log n), its count here is the key)
  and to skip columns, the comparisons of a sort and its merges, the entries `SeekScan` steps over, the Bloom filters (`Filter`,
  `FilterAdd`, which do not read a text), the running state of an aggregate and its result, `DELETE` of a whole table (`Clear`),
  virtual tables, and statements SQLite runs itself (`exec`, and the `sqlite3_step` that `db:rows` falls back to).
- `tests/ast/counts/sql.lua` (`lines.py`) and `guest_sql.lua` (`guest.py`) check every instruction with bytes
  (`tests/ast/run.sh`).

#### What a count build costs

Measured at commit `fbb55383` (nfcxx gcc back end, `-O2`), the default build against the same sources with
`-DNFCAST_COUNT_NODES`; the tier and the JIT off (their default). Instructions are cachegrind's (`--cache-sim=no`). Wall time is
the best of runs made while other builds loaded the 4-CPU VM (load 9 to 12 for most): 22 runs of the default build and 44 of the
count build, half of those with `NFCAST_COUNT_LINES` set. Trust the instructions; the times only show the order of size.

| Program | default | count build | instructions | default, wall | count build, wall (best; median) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `accum` | 714.4 M | 924.5 M | +29.4% | 49 ms | +18%; +17% |
| `fib` | 456.5 M | 567.3 M | +24.3% | 30 ms | +31%; +23% |
| `getters` | 1650.9 M | 1948.2 M | +18.0% | 108 ms | +18%; +20% |
| `helpers` | 1728.5 M | 2095.8 M | +21.2% | 103 ms | +29%; +18% |
| `integrate` | 851.4 M | 1062.2 M | +24.8% | 48 ms | +34%; +25% |
| `intloop` | 916.7 M | 1159.9 M | +26.5% | 57 ms | +36%; +28% |
| `mandel` | 235.4 M | 297.2 M | +26.3% | 17 ms | +22%; +35% |
| `osr` | 1357.4 M | 1734.3 M | +27.8% | 92 ms | +25%; +27% |
| `tables` | 2014.7 M | 2796.4 M | +38.8% | 174 ms | +26%; +26% |
| `strings` | 812.0 M | 882.4 M | +8.7% | 69 ms | +12%; +10% |
| `sort` | 785.9 M | 1289.8 M | +64.1% | 70 ms | +36%; +43% |
| SQL machine | 4397.2 M | 5896.0 M | +34.1% | 266 ms | +31%; +30% |

- The first eight are `tests/ast/bench/*.lua` with smaller sizes (`fib(27)`, and loop counts cut 10 to 15 times). `tables`
  appends to and rewrites an array of 400,000, walks a 100,000-key hash with `pairs` and updates two fields; `strings` builds
  60,000 pieces and runs `concat`, `gmatch`, `format`, `find`, `upper`, `sub` and `gsub`; `sort` sorts 100,000 integers, then
  3,000 `table.insert`/`remove` at the front of 1,000. The SQL one inserts 30,000 rows and runs four `SELECT`s five times
  (a filtered aggregate, one returning rows, a `GROUP BY` and a recursive CTE).
- A count build always counts, per line and with bytes: `NFCAST_COUNT_LINES` only adds writing the file at exit (under 0.05% of
  the instructions here). So node counts alone cost the same as lines and bytes.
- The bytecode interpreter was not measured (it needs a Lua to dump the chunks).
- The "+3.1%" of `intloop` under "Stats" is of the node counter alone, before the per-line counts were added.

## Speed

Measured once, on the host compiler (g++ -O2 for this engine, gcc -O2 for the reference Lua 5.4.9), best of three, seconds. Indicative
only; the back ends of nfcxx are not the same compiler.

| Program | Lua 5.4.9 | nfcast | |
| --- | --- | --- | --- |
| `fib(32)` (recursive calls) | 0.21 | 0.43 | 2.0x |
| two loops of 30 and 10 million additions and multiplications | 0.54 | 1.30 | 2.4x |
| 3 million array writes and reads, 200 thousand string keys, 10 million field reads | 0.54 | 0.69 | 1.3x |
| string building, `gmatch`, `find` | 0.37 | 0.30 | 0.8x |
| 3 million method calls allocating a table each | 0.68 | 0.82 | 1.2x |

A tree walker that rewrites itself is within a small factor of a register-VM written in C and tuned for years.

### What the inlining adds

`RUNS=3 tests/ast/bench.sh host gcc qbe` (programs in `tests/ast/bench/`, best of 3 runs, seconds; the machine was shared with other
jobs and its load changed during the runs, so times move by 10% to 30% between runs, and the "off" column of the same program
differed by that much between two runs of an unchanged engine; nothing asserts on them): `helpers` is 5 million iterations of a loop
calling small math helpers and predicates, a two-level call (`dist2` calls `sq` twice) and table accessors; `getters` is 3 million
iterations of method calls on objects with a metatable (`a:getx()`, `a:dot(b)` calling two getters, a setter); `fib` is `fib(32)`.
Times of the second inlining (parameters read where they are, arguments placed without virtual calls, loops and multiple
assignment accepted, sites inlined again after a guard failure; "before" is the engine of the commit it was developed on, "off" is
`NFCAST_INLINE=0` of the same engine):

| Target | Program | before | after | off (after) | before / after |
| --- | --- | --- | --- | --- | --- |
| host g++ -O2 | `helpers` | 2.16 | 2.19 | 3.15 (noisy; 2.5 to 3.2 in other runs) | 0.99x |
| | `getters` | 1.89 | 1.97 | 2.52 | 0.96x |
| | `fib` | 0.46 | 0.44 | 0.48 | 1.05x |
| nfcxx, gcc back end | `helpers` | 3.60 | 3.36 | 5.81 | 1.07x |
| | `getters` | 2.96 | 2.71 | 4.25 | 1.09x |
| | `fib` | 0.88 | 0.93 | 0.98 | 0.95x |
| nfcxx, qbe back end | `helpers` | 6.75 | 6.38 | 9.04 | 1.06x |
| | `getters` | 4.99 | 4.76 | 7.37 | 1.05x |
| | `fib` | 1.47 | 1.51 | 1.61 | 0.97x |

Those wall times cannot show a difference of 5% (the same engine measured twice differs by more), so the honest summary is "no
slower, a little faster on the back ends"; the instruction counts below are the measurement. The same reference Lua 5.4.9 takes
1.2 to 1.3 s on `helpers`, 1.2 s on `getters` and 0.16 s on `fib` on this machine, so the loops that call small functions are still
about 1.7x (`helpers`) to 1.6x (`getters`) slower than Lua with the host compiler and inlining on, and `fib` 3x.

Instructions, which do not depend on the load of the machine (callgrind, the host build, 100 thousand iterations of `helpers`,
60 thousand of `getters`, `fib(24)`; before = the engine before this change, after = this one; "off" runs the same engine with
`NFCAST_INLINE=0`):

| Program | before, inlining | before, off | after, inlining | after, off | saving before | saving after |
| --- | --- | --- | --- | --- | --- | --- |
| `helpers` | 461.2 M | 568.4 M | 430.4 M | 570.2 M | -18.9% | -24.5% |
| `getters` | 437.8 M | 517.2 M | 429.3 M | 518.8 M | -15.4% | -17.3% |
| `fib(24)` | 89.1 M | 90.1 M | 88.1 M | 90.4 M | -1.1% | -2.5% |

So the gain over the first inlining is 6.7% of the instructions of `helpers` and 2% of `getters`: the saving relative to no
inlining went from 15% to 19% up to 17% to 25%, not to the several times that a compiler's inliner gets, because the nodes of the
body, not the call, are most of what is left. What was done and what it bought, from the callgrind
profile of a loop of `sq(i % 100)` and `clamp(i % 200, 20, 150)` (400 thousand inlined calls, 259.1 M instructions before):
placing the arguments by a plan instead of `push_args` and the argument nodes (no virtual call or loop per pure argument; the
callee expression when it is a local or an upvalue is read directly): -7.2 M instructions (259.1 to 251.9 M); substituting the
parameters that are locals or constants on top: -7.4 M (to 244.5 M); that is 36 instructions per call out of roughly 600 per
call including the loop around it (an inlined call still costs about 100 instructions: the frame, the guard, the results, and the nodes of
the body, which are unchanged: a substituted parameter is a virtual call to `SubstLocal::eval` instead of one to `LocalNode::eval`,
so the read costs the same and what is saved is the copy and the evaluation at the call). The operator nodes that take those
operands are the next step, done in the section below. What would save more: for the method
benchmark a cache for methods inherited through `__index` (`getters` spends about a quarter of its instructions in
`find_str` / `index_slow` looking the method up in the instance, missing, and then in the class, which inlining does not touch).
That is the honest size of the gain for a tree walker that inlines by cloning: about 20% to 25% of the instructions in a loop made of small
calls, and 1% to 3% for `fib`, where the unrolled level contains the same two calls it replaced. The tier does not use the clones
(see "What the tier does with it"): it compiles whole kernels, and the inlining helps what stays interpreted.

### Operators that read their operands in place

The arithmetic and comparison nodes (`ArithII`, `ArithNN`, `CmpII`, `CmpFF` in `nfcast_nodes.cpp`) are instantiated for the
shape of each operand: `kLocal` (a local of the running frame that is not boxed, or a substituted parameter that reads an outer
frame, `SubstLocal`), `kConst` (a constant or `SubstConst`), or `kGen` (anything else, evaluated through its node as before). A
binary operation of two leaves therefore reads its operands itself, with no virtual call to them, and makes one virtual call (its
own `eval`) instead of four. The shape is taken when the node is specialized, after the function is complete (a boxed local is
then known), by `respec_shape`; the operand nodes stay the parents, so the generic path, the messages of errors (`describe`) and
the tier's view (`ArithBase`, `CmpBase` with `l_`, `r_`) are unchanged. The type guards and the deopts are the ones the nodes had.
An `Uninit` node and the generic `ArithGen` / `CmpGen` evaluate their operands through the nodes, as before. The 25 operator
templates (10 integer, 7 number, 4 integer and 4 float comparisons) times 9 shapes make 225 classes; the build time this adds was
not measured. `EqNode` (`==`, `~=`) is not specialized.

Tried first and dropped: reading the operand through a run-time switch on its kind inside the existing nodes. That removed the
leaf calls (the leaf bodies went from about 28 M to 6 M instructions in `helpers`) but the switch cost more than the calls it
replaced, and the whole went up by 15 M. The shapes are compile-time, which is why the templates.

Instructions (callgrind, host g++ -O2, the same programs and sizes as the table above: `helpers` 100 thousand iterations,
`getters` 60 thousand, `fib(24)`; "before" is the commit this change was made on, "after" this change; "off" is `NFCAST_INLINE=0`):

| Program | before, inlining | before, off | after, inlining | after, off | change, inlining | change, off |
| --- | --- | --- | --- | --- | --- | --- |
| `helpers` | 433.5 M | 614.6 M | 392.6 M | 574.7 M | -9.4% | -6.5% |
| `getters` | 431.1 M | 545.5 M | 427.2 M | 541.6 M | -0.9% | -0.7% |
| `fib(24)` | 93.3 M | 97.7 M | 84.4 M | 88.8 M | -9.6% | -9.1% |

The saving of the inlining itself (on against off, same engine) went from 29.5% to 31.7% for `helpers`, from 21.0% to 21.1% for
`getters`, and from 4.5% to 4.9% for `fib`. `getters` gains nothing: its time is method lookup (`find_str`, `index_slow`), not
arithmetic. The gain on `helpers` is above the 3% that would have justified the complexity.

The wall times of this change were not measured (nothing asserts on them, and the machine's load moves them by more than the gain).
The same test programs print the same output with inlining on, early and off (`tests/ast/bench.sh` checks that), and a Lua program
that exercises every operator over every pair of values (integers, floats, strings, nil, booleans, tables with metamethods) with
its operands as locals, constants, inlined parameters and boxed locals prints the same as the commit before, and as Lua 5.4.

### Speed of the tier

`tests/ast/bench_tier.sh` runs the programs of `tests/ast/bench` with the tier off and with it compiling every function at its first call
(wall seconds, one machine with four cores that other jobs were using, so the figures are good to about 20%; the interpreter and
warm-cache figures are the best of three, the cold-cache figure is one run). Every run prints what the interpreter prints.

| Program | back end | interpreter | tier, cache empty | tier, cache warm | |
| --- | --- | --- | --- | --- | --- |
| `fib(32)` | qbe | 1.35 | 0.35 | 0.03 | 45x |
| `fib(32)` | gcc | 0.93 | 0.24 | 0.03 | 31x |
| `intloop`: integer loop, 30 million iterations | qbe | 2.08 | 0.43 | 0.16 | 13x |
| `intloop` | gcc | 1.40 | 0.26 | 0.04 | 35x |
| `accum`: a sum that becomes a float, 30 million iterations | qbe | 1.73 | 0.38 | 0.08 | 22x |
| `accum` | gcc | 1.07 | 0.24 | 0.03 | 36x |
| `mandel`: Mandelbrot over a 200 by 200 grid | qbe | 0.43 | 0.30 | 0.03 | 14x |
| `mandel` | gcc | 0.30 | 0.25 | 0.02 | 15x |
| `integrate`: 20 integrations of 500000 steps | qbe | 2.72 | 0.45 | 0.16 | 17x |
| `integrate` | gcc | 1.68 | 0.25 | 0.02 | 84x |
| `osr`: loops of the main chunk and of a function called once that is not a kernel | qbe | 6.74 | 1.14 | 0.28 | 24x |
| `osr` | gcc | 2.90 | 0.91 | 0.12 | 24x |

"Cache empty" includes the compile (a few tenths of a second per function; the programs have one or two functions); "cache warm" is
every run after the first one of a program, when the shared object is only loaded. The last column is the interpreter's time over the
warm time; the warm times of a few hundredths of a second include starting the process and loading the object, so the quotients are
rough. The programs: `fib(32)`; ten calls of a function
that runs a loop of three million iterations of `s + i * 3 % 7` (`intloop`); the same shape with a sum that starts as the integer 0
and becomes a float, a number of either kind (`accum`); the Mandelbrot iteration count over a 200 by 200 grid (a `while` loop and a
multiple assignment on floats; 1.5 million iterations, so little time to gain on); twenty integrations of 500000 steps that call
another kernel through an upvalue and read a numeric upvalue.

`osr` (new, `tests/ast/bench/osr.lua`) is the case the other programs are not: a loop of 30 million iterations of `s + i % 7` and one of
10 million iterations of a float recurrence in the main chunk, and a loop of 30 million iterations in a function that is called once and
is not a kernel as a whole (it makes a table). The interpreter takes the whole run; with the tier each loop is compiled at its first
iteration boundary (here: threshold 1; at the default 50000 iterations the loop runs 50000 iterations in the interpreter first) and
taken over, the table and the `print`s stay in the interpreter. The figures of the other programs did not change within the noise of the
machine (the tier off, the same engine without and with the new hooks: `intloop` 1.28 s against 1.33 s, `accum` 0.98 against 0.99, `fib`
0.87 against 0.89, `integrate` 1.23 against 1.22, `mandel` 0.31 against 0.25, best of three, host gcc back end). With the cache empty
and the threshold at 1, a program whose main chunk calls kernels from loops pays for the compile of the loops too (`mandel`: 0.25 s
interpreted, 0.79 s with an empty cache, 0.02 s with the cache warm: its three loops of the main chunk are each a compile of about 0.2 s); the
default threshold avoids that for loops that do not run long.

**The math functions as operations** (`tests/ast/bench/mathfn.lua`: a clamp with `floor`, `min`, `max` and `ceil` over 6 million
iterations and a sum of `sin`, `cos`, `fmod`, `log` and `exp` over 2 million, both in functions called once, and two loops of the
main chunk, through locals that hold the functions; `mathbind.lua` is the same program with the functions as fields, `math.floor(x)`).
Seconds of CPU time, best of three, on a machine other jobs were loading (about 20%); the C tier at threshold 1 with the cache warm,
the JIT alone (`NFCAST_TIER_OSR=0 NFCAST_JIT_TIERUP=0`, default thresholds; `BENCH_JIT=1 tests/ast/bench_tier.sh`):

| Program | back end | interpreter | C tier, cache warm | JIT alone |
| --- | --- | --- | --- | --- |
| `mathfn` (locals) | pathb | 2.58 | 0.16 | 0.25 |
| `mathfn` | gcc | 2.49 | 0.12 | 0.31 |
| `mathbind` (fields) | pathb | 3.08 | 0.19 | 0.26 |
| `mathbind` | gcc | 2.38 | 0.15 | 0.29 |
| `mathbind`, `NFCAST_BIND=1` | pathb | 2.64 | 0.17 | 0.31 |
| `mathbind`, `NFCAST_BIND=1` | gcc | 2.56 | 0.12 | 0.25 |

Before the change every one of these loops was refused by both tiers (`a call of 'an upvalue', which is not a script function now`;
`a call of a library function the tier does not lower` with the binding; the JIT's helper call made `min(...) + max(...)` "two calls
in one operation"), and the tier columns were the interpreter's time plus the looks: 2.99 and 3.78 s for `mathfn` on gcc. The JIT's
profile of `mathfn` (`--jit-profile`, 80 samples in 0.31 s) has 54% of the samples in the four loops and 46% outside, which is the
interpreter's first 50000 iterations of each loop and libm (`sin`, `cos`, `log`, `exp` are calls in both tiers): the float loop
with `floor` has 15 samples, the clamp 13, the integer `min` / `max` loop 10 and the libm loop 5 of its own.

**Table elements read by compiled code** (`tests/ast/bench/tables.lua`: sums, a dot product and a maximum over arrays of 200000
integers and floats in functions that take the tables, twenty rounds; two loops of the main chunk that read elements into sums;
a prefix sum that stores). CPU seconds, best of three, the same loaded machine:

| Program | back end | interpreter | C tier, cache warm | JIT alone |
| --- | --- | --- | --- | --- |
| `tables` | pathb | 1.14 | 0.41 | 0.49 |
| `tables` | gcc | 0.93 | 0.23 | 0.29 |

Before, the C tier refused every one of these loops (`an expression the tier does not lower`) and the JIT four of seven (`a table
element read into a local`): 1.03 s interpreted, 1.35 s and 1.02 s with the tiers on gcc. What is left is the interpreter's: the
JIT's profile of the run has 5% of its samples in the seven compiled loops and 95% outside. That is the loop that fills the two
arrays (each store appends, which is a deopt: 400000 of them), the calls the one version of a loop's code does not fit (`dot(ai,
af)` after `dot(af, af)`, `maxof(af)` after `maxof(ai)`), and in the C tier the prefix sum, which stores.

**Appends, safe points and versions in compiled code** ("Allocation and safe points", "Versions"; `tests/ast/bench/append.lua`
fills three arrays of two million elements by `a[i] = v`, `b[#b + 1] = v` and a counted append under a condition, and sums them).
Seconds, best of five, the driver of the commit before (first row of each pair) and after, built by nfcxx and run one after the
other on a machine that two other jobs were loading; the interpreter and C tier columns are there to show the noise, as neither
changed:

| Program | back end | driver | interpreter | C tier, cache warm | JIT alone | deopts | guard misses |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `tables` | gcc | before | 0.85 | 0.21 | 0.28 | 450000 | 20 |
| `tables` | gcc | after | 0.81 | 0.23 | 0.11 | 0 | 0 |
| `append` | gcc | before | 0.36 | 0.33 | 0.25 | 3250000 | 0 |
| `append` | gcc | after | 0.31 | 0.31 | 0.09 | 0 | 0 |
| `ext` | gcc | before | 0.84 | 0.68 | 0.11 | 0 | 0 |
| `ext` | gcc | after | 0.77 | 0.68 | 0.09 | 0 | 0 |
| `mathfn` | gcc | before | 2.22 | 0.13 | 0.27 | 0 | 0 |
| `mathfn` | gcc | after | 2.26 | 0.13 | 0.27 | 0 | 0 |
| `tables` | pathb | before | 1.22 | 0.41 | 0.38 | 450000 | 20 |
| `tables` | pathb | after | 1.24 | 0.39 | 0.24 | 0 | 0 |
| `append` | pathb | before | 0.43 | 0.37 | 0.26 | 3250000 | 0 |
| `append` | pathb | after | 0.40 | 0.39 | 0.09 | 0 | 0 |
| `ext` | pathb | before | 1.20 | 1.02 | 0.10 | 0 | 0 |
| `ext` | pathb | after | 1.24 | 0.93 | 0.09 | 0 | 0 |
| `mathfn` | pathb | before | 2.85 | 0.20 | 0.28 | 0 | 0 |
| `mathfn` | pathb | after | 2.45 | 0.17 | 0.26 | 0 | 0 |

The steps, each chosen by the JIT's profile of the one before (`--jit-profile`, a driver built with g++ -O2, CPU time): `tables`
began with 20% of 147 samples in the compiled loops and `append` with 12%. With the store through the helper and the safe points,
`tables` went from 0.37 s to 0.31 s and `append` from 0.28 s to 0.11 s, and `append` still had 77% of its samples outside the
loops: callgrind put them in `Table::set_int` and the helper around it, one call per element. The append in place took `append` to
0.077 s (72% of the samples in the loops; its 5.2 million calls of the helper became 15, the ones that grow the array). `tables`
was then at 0.34 s with 12% in the loops, the rest being the twenty calls of `dot` and `maxof` that the one version did not fit;
with the versions it is 0.082 s, with 79% of the samples in the loops. `ext` and `mathfn` have no store that grows a table and no
call in their loops with another kind, and are unchanged; a loop with a store or a call pays the compare at its edge, which these
numbers do not show.

**Tables made in loops, and fields** ("Tables made in the loop", "Fields"). `tests/ast/bench/ctor.lua`: a million three-element tables that
stay in a local, a million pairs stored into an array and read back through a local, a million empty tables that take two stores.
`tests/ast/bench/particles.lua`: 200000 records of four fields made by a constructor, twenty rounds of updates of their fields, a sum
into the fields of one record. CPU seconds (user and system), the least of nine runs for the JIT alone, with the drivers of the commit
before and after taken in turn, on a machine that other jobs were loading:

| Program | back end | JIT alone, before | JIT alone, after | compiled loops, before and after |
| --- | --- | --- | --- | --- |
| `ctor` | gcc | 0.60 | 0.44 | 0 and 4 |
| `ctor` | pathb | 0.67 | 0.41 | 0 and 4 |
| `particles` | gcc | 0.54 | 0.18 | 0 and 4 |
| `particles` | pathb | 0.64 | 0.17 | 0 and 4 |

`tables`, `append`, `ext` and `mathfn` did not change (within 0.002 s). Before, every loop of the two was refused, so all the JIT's samples
were outside. After, `particles` has 62% of its samples in the loops, most of them at the checks of the first field read of a record,
where the record's memory comes in. `ctor` has 7%: callgrind puts 40% of its instructions in `malloc` and `free` (a table and its
array part are two blocks) and most of the rest in the constructor's helper and the collector. So the next step the profile asks
for is the allocator that the interpreter shares, not the code. No bench program makes strings or closures in a hot loop.

A **self tail recursion** is a loop in the native code (see "Soundness", Depth). The program `local function loop(n, acc) if n == 0 then
return acc end return loop(n - 1, acc + 1) end print(loop(1000000, 0)) print(loop(3000000, 0.5))`, qbe, warm cache, best of three on a
machine that other jobs were loading (a factor of 1.5 is the noise): the interpreter 0.89 s; the tier before the change 2.8 s at
threshold 1 and 3.8 s at the default threshold, where every compiled run went up to the depth limit, was abandoned, and the
interpreter started it again, eight times per version, before the version was given up; after the change 0.039 s at threshold 1 and
0.13 s at the default threshold, where the first 2000 calls of each version run in the interpreter and the rest run natively in one
entry, with no abandoned run.

**Mutual tail recursion** is a jump too (see "Soundness", Depth). The program `is_even(1000000)` and `is_odd(1000001)` (`return is_odd(n - 1)`
and `return is_even(n - 1)`, each returning a boolean), with the tier at its default threshold and at threshold 1, best of three, warm
cache. The machine was loaded and the interpreter's own time moved between the two sessions (0.66 s and 1.05 s on qbe), so the rows compare
the drivers of one session with each other: the driver of the commit before the change (`tests/ast/driver.cpp` built from `origin/main`)
and the one after it, run one after the other:

| back end | driver | interpreter | tier, default threshold | tier, threshold 1 |
| --- | --- | --- | --- | --- |
| qbe | before | 1.05 s | 2.42 s | 2.20 s |
| qbe | after | 0.66 s | 0.07 s | 0.06 s |
| gcc | before | 0.38 s | 1.48 s | 1.20 s |
| gcc | after | 0.53 s | 0.03 s | 0.03 s |

Before the change the tier was 2.3 times slower than the interpreter on qbe and 3.9 on gcc. After it, the two calls run natively in one
entry each (`tier_calls` counts them, and nothing is abandoned), and the program is 9 to 18 times faster than the interpreter. The
other benchmarks of `tests/ast/bench` are where they were within the noise (`fib` and `mandel` on both back ends, before and after).
Earlier, when the change was first measured on the same machine at a higher load, the interpreter was 0.68 s and the tier 1.44 s (qbe) and
0.25 s and 0.81 s (gcc). The fix (`tier_dispatch`'s given-up path, and the jumps) was chosen over making such groups interpreted again:
refusing to compile them would keep the interpreter's speed, and the jumps give the native speed for the same code, which is the larger gain.

**The pathb-jit route** ("In process through pathb-jit"), the same script with `NFCAST_TIER_JIT=pathb` in the environment, Path B,
one session, the default route first (seconds):

| Program | interpreter | default route, cache empty | warm | pathb-jit route, cache empty | warm |
| --- | --- | --- | --- | --- | --- |
| `fib` | 0.38 | 0.53 | 0.02 | 0.19 | 0.02 |
| `intloop` | 1.00 | 1.11 | 0.04 | 0.38 | 0.04 |
| `accum` | 0.81 | 1.05 | 0.06 | 0.44 | 0.07 |
| `mandel` | 0.25 | 1.54 | 0.01 | 0.50 | 0.01 |
| `integrate` | 1.09 | 1.07 | 0.02 | 0.37 | 0.03 |
| `osr` | 2.21 | 1.63 | 0.11 | 0.57 | 0.11 |
| `mathfn` | 2.39 | 2.24 | 0.17 | 0.83 | 0.17 |
| `tables` | 1.16 | 4.04 | 0.38 | 1.70 | 0.38 |

With the cache empty every program is 2.4 to 3 times faster on the route (the compiles are what a first run is). With the cache
warm the two are the same within the noise: it is the same code generator's code. (`getters` and `helpers` compile nothing or
little, and their rows only showed the noise of the machine.)

What the tier does not help: a work that is not a kernel (tables, strings, native functions, closures in the hot part), and a loop whose
iterations are cheap enough that the compile of 0.2 to 0.3 s is not paid back. A tiny kernel called from an interpreted loop
gains little when the loop stays interpreted (ten million calls of `x * 2 + 1` from a loop at the top level, with the on-stack replacement
off: 0.53 s to 0.54 s on the host compiler); with the loop taken over too the whole thing is native: the same program with the default
thresholds, gcc back end, 0.72 s interpreted, 0.36 s the first time (it includes the compile) and 0.05 s with the cache warm. With the tier off the
engine runs as fast as before the hooks: measured with the host g++ -O2, best of three, with the tier off
against the engine of the milestone-1 commit: `fib(32)` (with `fib(20)` and `fib(27)` before it) 0.44 s against 0.46 s; 5 million
calls of a function that reads a table field, so is not a kernel, and `fib(30)`, 0.44 s against 0.42 s; the loop of ten million calls of a
tiny kernel 0.53 to 0.61 s against 0.52 to 0.58 s over three repetitions; `intloop` 0.93 against 0.99, `mandel` 0.23 against 0.25,
`integrate` 1.02 against 1.08, `accum` 0.67 against 0.70: no difference beyond the noise of a machine that other jobs were using (about
10%). A `State` without a tier pays one pointer test per call and per loop iteration.
