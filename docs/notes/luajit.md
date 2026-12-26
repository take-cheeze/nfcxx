# LuaJIT and nfcast: a survey, and the LuaJIT 3.0 syntax in nfcast

nfcast (`lib/ast`, [ast.md](ast.md)) runs a Lua 5.4 subset. This note compares it with LuaJIT. It covers LuaJIT 2.1 as it is,
and the 3.0 plans: the syntax Mike Pall announced for 3.0 (LuaJIT issue #1475, "LuaJIT 3.0 Syntax Extensions") and later
backported in part to v2.1 (issue #1476; commit a2ce811, "Backport some v3.0 syntax extensions", and its follow-ups), and the
roadmap of the rest of 3.0 (issue #1092, "v3.0 Tracking Issue"). It then says what nfcast took over and how each piece works in
nfcast's interpreter, inliner, C tier and JIT. Everything listed as implemented is on by default. `NFCAST_EXT=0` in the
environment, or `State::ext_syntax = false` before `open_libs`, gives the strict Lua 5.4 parser and leaves out the LuaJIT
libraries.

## What LuaJIT is, next to nfcast

| LuaJIT 2.1 | nfcast |
|---|---|
| Lua 5.1 with parts of 5.2 (`goto`, `\z`, hex floats; `LUAJIT_ENABLE_LUA52COMPAT` adds more); numbers are doubles, 64-bit integers only as FFI cdata (`1LL`) | Lua 5.4: 64-bit integers and floats, integer division `//`, the bitwise operators `& \| ~ << >> ~`, `<const>` |
| An interpreter written in assembly (DynASM), with a trace compiler: hot loops and side exits are recorded into an SSA IR, optimized (folding, CSE, LOOP peeling, alias analysis, allocation sinking) and emitted as machine code | Self-specializing AST nodes, inlining of small functions by cloning, a C tier that writes C++ for hot numeric functions and loops and compiles it through nfcxx, and an x86-64 JIT for loops ([ast.md](ast.md), "Tiering", "JIT") |
| FFI: C declarations parsed at run time, cdata, callbacks | Host objects and functions registered from C++ (`nfcast.hpp`) |
| Libraries: `bit`, `jit` (`jit.on/off/flush`, `jit.opt`, `jit.util`, `jit.p` profiler, `jit.v`/`jit.dump`), `string.buffer`, `table.new`, `table.clear`, `ffi` | The base, string, table and math libraries ([ast.md](ast.md), "The language"); a sampling profiler of the JIT's loops (`--jit-profile`) |
| Coroutines, `goto`, `__gc` | Not there |

Most of LuaJIT's speed comes from its trace compiler and its assembly interpreter. Neither carries over to nfcast, whose
design is a different one (Truffle's, at the AST level). What does carry over is the language that LuaJIT's users write: the
3.0 syntax, and the two libraries that portable LuaJIT code leans on, `bit` and `table.new` / `table.clear`.

## The 3.0 syntax

LuaJIT's plan for 3.0 adds operators and statements that other languages have. Most of it was backported to v2.1 (a2ce811). The
rest stays 3.0-only because it needs new metamethods or a new VM. nfcast takes the syntax in both groups where it fits a 5.4
language:

| Syntax | LuaJIT | nfcast |
|---|---|---|
| `c ? a : b` (ternary) | 2.1 backport | Yes. A constant condition folds. The middle value may not be a method call without parentheses: `c ? o:m() : d` is refused, `c ? (o:m()) : d` is fine. A call in the last value keeps all its results |
| `a ?. b`, `a?.[k]`, `f?.(x)`, `o?.:m()`, `o:m?.()` (safe navigation) | 2.1 backport | Yes. Each link is evaluated once. A nil link makes the whole chain nil, and makes a statement such as `a?.b = 1` or `a?.f()` do nothing. A chain that ends in a call keeps all the call's results in a `local`, an assignment and a generic `for`, but only the first in an argument, a `return` and a table item. This is LuaJIT's VCALLNAV, which only its assign_adjust expands |
| `a ?? b` (nil-coalescing) | 2.1 backport | Yes. `b` is evaluated only when `a` is nil. `false ?? 1` is `false` |
| `!a`, `a && b`, `a \|\| b`, `a != b` | 2.1 backport | Yes, as `not`, `and`, `or`, `~=`. `a != b` used as a statement errors with "'=' expected near '!'", as in LuaJIT |
| `~>>` (arithmetic right shift) | 2.1 backport | Yes, on 64-bit integers. The count is taken the way Lua 5.4 takes it: a negative count shifts left, and a count of 64 or more gives 0 or -1. The metamethod is `__sar`, which is 3.0's |
| `+= -= *= /= %= &= \|= ~= <<= >>= ~>>= ..=` (compound assignment) | 2.1 backport | Yes; there must be no space before the `=`. `x ~= y` is xor-assignment as a statement and still not-equal in an expression. A local, a constant or a key that is a local or a constant is read again for the store; any other object or key is evaluated once. `^=` is not an operator, as in LuaJIT. `//=` is added, because nfcast has `//` |
| `continue` (soft keyword) | 2.1 backport | Yes. It must be the last statement of its block, optionally followed by `;`. `continue` used as a name still works. In a `repeat`, a `continue` that would skip a local the `until` reads is an error: "<continue> jumps into the scope of local 'x'" |
| `const x = e`, `const function f` (soft keyword) | 2.1 backport | Yes; the same as `local x <const>`. A `const` may not be shadowed in its scope: "attempt to re-declare const variable 'x'". `const` used as a name still works |
| `x -> e`, `\|a, b\| -> e`, `\|\| -> e`, `\|...\| -> do ... end` (short functions) | 2.1 backport | Yes |
| `1_000_000`, `0x_ff` (underscores in numbers) | 2.1 backport | Yes |
| `;;` (empty statements) | 2.1 (0218af7) | Already Lua 5.4 |
| `# 123 "file"` in column 1 (line directive) | 2.1 (c41d727) | Yes. It sets the line, and the chunk name that error messages use. The name is a string with Lua's escapes, on the one line. A name that starts with `@` or `=` is shown without it, one that starts with a space is a string chunk (`[string " text"]`), any other a file name. `#10"foo"` is the same as `# 10 "foo"` |
| `...name` (named varargs) | 3.0 | Yes. `name` is a `const` table of the extra arguments with `n` set to their count; `...` still works. When the function only reads `name[k]` and `name.n` (no other use, no closure that captures it, no store into it), the table is never built: those reads take the frame's varargs (`VaIndexNode`). The 3.0 plan says the same: "the VM can avoid the table allocation when it is only read by indexing" |
| Bit metamethods (`__band` ...) | 3.0 | Already Lua 5.4, plus `__sar` |
| `//` | 3.0 | Already Lua 5.4 |
| Compound-assignment metamethods (called with a third argument `true`) | 3.0 | Yes. `a += b` calls `__add(a, b, true)` when it calls a metamethod, and so do the other compound operators (`a ..= b` calls `__concat(a, b, true)` for the last pair, the one with `a`). The metamethod may update `a` in place and return it. `a + b` passes two arguments, as before |

The precedences are LuaJIT's. `??` has the precedence of `or`. `?:` sits above an expression list and below every binary
operator, and is right-associative: `a ? b : c ? d : e`. `~>>` has the precedence of the other shifts.

### Tests

`tests/ast/luajit/tier_ext.lua` has `??`, the compound assignments to computed keys and the named varargs in hot kernels and
loops (all seven configurations, the JIT's included); `tests/ast/jit.cpp` has them as table cases with their counters and as a
second batch of 300 generated table programs, `tests/ast/tier.cpp` as a section of its own.

`tests/ast/luajit/*.lua` run in the seven configurations of `tests/ast/run.sh` (plain, early and no inlining, the tier at threshold
1 with and without early inlining, the tier in the background, and the JIT). Their `.out` files are nfcast's own. Each was
checked against LuaJIT v2.1 (built from its git HEAD, which has the backports) wherever the two languages agree. Where they do
not, the difference is Lua 5.4's: integers, 64-bit shifts, error messages that name the variable after the message,
`math.mininteger`, and `table.new` without `require("table.new")`. `run.sh` also checks that `NFCAST_EXT=0` refuses
`syntax.lua`. `tests/ast/jit.cpp` checks which loops with the new syntax the JIT compiles.

## How each piece is built

All of the syntax is parsed into nodes the engine already had, plus seven new node classes:

- **ContinueNode.** Its `exec` returns the control code `C_CONTINUE`. A loop node treats that code like the end of an iteration;
  a block stops on any code that is not `C_NORMAL`.
- **CondNode `{c, a, b, multi}`.** This is `?:`. With `multi` set, it forwards the results of a call in `a` or `b`.
- **CoalesceNode `{l, r}`.** This is `??`.
- **BindNode `{slot, e, check}`.** It stores the value of `e` in a hidden local slot. With `check` set, it is true when that value
  is not nil.
- **TempNode `{slot, desc}`.** It reads the hidden slot back. `desc` is the name of what was stored, so an error says
  `(field 'a')`, as it would for the expression itself.
- **VarargPackNode.** It builds the table of `...name`.
- **VaIndexNode `{key}`.** `name[k]` or `name.n` of a `...name` whose table is never built: the frame's varargs and their count.
  The parser counts the uses of `name` and keeps the reads that are `name[k]` or `name.n` (an assignment target is not one). When
  the two counts agree at the end of the body and no closure captures `name`, it rewires those reads to VaIndexNode and declares
  `name` as nil.

A compound assignment marks its operator node (`Node::compound`, which a rewrite and the inliner's clone keep); `arith_slow` and
`concat_slow` then pass `true` as the metamethod's third argument.

A hidden slot is a `local` of the function that no name refers to. A safe-navigation link `a?.b` becomes a guard
`Bind(s, a, check)` and the value `Temp(s).b`. A chain becomes `Cond(g1 and g2 ..., value, nil)`. A statement becomes
`if g1 and g2 ... then statement end`. A compound assignment `t[f()] += 1` binds `t` and `f()` to two hidden slots and becomes
`Temp(t)[Temp(k)] = Temp(t)[Temp(k)] + 1`. With `t[k] += 1`, `t` and `k` are locals, so no slot is needed.

### The tiers

- **Inliner.** It clones the new node classes like the others (`nfcast_inline.inc`). A function that uses the new syntax can
  therefore be inlined, and the error messages of the clone keep the variable names.
- **C tier.** `continue` is a `goto` to a label at the end of the loop body. Every loop body is emitted as
  `{ body } nfct_kN:;`, so the label sits after the locals of the body and before the increment of a `for` or the condition of a
  `repeat`. `?:` is C's `?:` when both values are pure; otherwise it is a temporary with an `if`. Its type is the type of both
  values, or the tier's "integer or float" number type (`Y_N`) when one is an integer and the other a float. A `?:` with any
  other mix of types is refused. `~>>` is
  `nfcr_sar` (`nfcast_tier_rt.h`).
- **JIT.** `continue` jumps to the loop's continue label: the head of a `while`, the condition of a `repeat`, the increment of a
  numeric `for`. That includes the takeover forms, and a `continue` in a statement that the code hands to the interpreter (a
  call in a chain) ends the chain there. `?:` is a branch; both values must have the same type, and a `?:` that would be
  evaluated with a value already pushed, such as inside the arguments of a call, is refused. `~>>` is `sar` with Lua's count
  rules. Compound assignment is the plain assignment it is parsed to, so `s += i` and `a[k] += 1` (with `k` a local) compile.
- **`??`.** The tiers compute numbers and booleans, which are never nil, so `x ?? y` is `x` and `y` is not evaluated (the C tier
  does not even lower it: `x ?? side()` compiles when `side` is not a kernel). Two places can have a nil. In the C tier, a call of a
  function that returns nothing: its `??` is the call, then `y`. In the JIT, a table element or a vararg: `a[k] ?? y` reads the
  element as the kind of `y`, a nil gives `y` (for a table only when it has no metatable; a table with one is a deopt, since
  `__index` may answer), any other kind is a deopt. The two values of such a `??` must be of one kind.
- **A compound assignment to a computed key** (`hist[i % 16 + 1] += 1`) is a block: the key is evaluated once into a hidden slot
  (BindNode), and the read and the store read the slot (TempNode). Both tiers lower the bind as a declaration of the slot and the
  read as a local. In the JIT the slot has a register like any local of the loop and is written back at a deopt, so the store the
  interpreter completes reads the key the code computed. The C tier has no tables, so it only meets this in a kernel that is
  refused for the table anyway.
- **Reads of a named vararg** (`...args`, VaIndexNode: the table is never built). In the JIT `args.n` is the frame's count and
  `args[k]` an extra argument of the frame, read like a table element: as an integer or a float (another kind is a deopt), or for
  its truth, where a key past the end is false with no deopt (nothing can answer for a vararg). The C tier takes `args.n` and
  `args[1]` with a constant key in a loop it takes over (a vararg function is never a kernel as a whole): the extra arguments of a
  frame do not change while it runs, so they are read once at entry, with their kind as an entry guard like a global's. A key
  that is not a constant is refused there.
- **Not compiled.** Safe navigation: every link is followed by a field, an index or a call of the value, which are not numbers
  (the tiers say `a link of a safe navigation chain`). A compound assignment whose object is not a local (`t.x[k] += 1`), and `..=`.
- **Compound metamethods.** The tiers compile numbers only, so a compound operator never reaches a metamethod in their code; a
  value that is not a number leaves it, as before.

## The libraries

- **`bit`.** LuaJIT's BitOp: `tobit tohex bnot band bor bxor lshift rshift arshift rol ror bswap`. These are 32-bit operations
  with LuaJIT's results, not Lua 5.4's 64-bit operators. A float is converted the way LuaJIT converts it (rounding to nearest
  even, then wrapping modulo 2^32), a numeric string is accepted, and a shift count is taken modulo 32. `tohex(x, n)` gives `n`
  digits (8 by default, upper case when `n` is negative, at most 254), with `x` masked when `n` is less than 8. A
  non-number argument errors with "bad argument #1 to 'bit.band' (number expected, got table)"; LuaJIT names the function `'?'`
  there.
- **`table.new(narray, nhash)`.** It returns an empty table with room for `narray` array items. Sizes are clipped to 2^26.
- **`table.clear(t)`.** It sets every item to nil and keeps the table's capacity and metatable.

In LuaJIT both table functions need `require("table.new")` / `require("table.clear")`. nfcast has no `require`, so they sit in
`table` directly.

Not taken over:

- **The `jit` module.** A global `jit` is how programs detect LuaJIT (`if jit then ... ffi ... end`). In nfcast it would send
  them down paths that need the FFI.
- **`ffi`, `string.buffer`, `goto`, coroutines.** Each is a project of its own, and none is part of the 3.0 syntax.

## The rest of the 3.0 roadmap (issue #1092)

The tracking issue lists what "may be handled" in the 3.0 cycle, "but there's no guarantee for that". Most of it is about LuaJIT's
own implementation, and nfcast's design already answers some of it a different way:

| Roadmap item | What it says | nfcast |
|---|---|---|
| Baseline | 64-bit little-endian CPUs with double-precision FP and 128-bit SIMD; x64 (x86-64-v3), ARM64, RV64; 2.1 stays for older ones | The JIT is x86-64 only; the C tier runs wherever nfcxx compiles |
| Unified IR | "Use a unified IR for all levels" (XI-SSA) | The AST is the one representation of the interpreter, the inliner, the C tier and the JIT (`TierView`) |
| Self-hosted VM | The VM and all builtins written in Lua, to avoid mismatches between interpreter and compiler and drop the `*.dasc` assembly | Not taken: the engine is C++. The mismatch problem is handled by differential tests (`tests/ast/run.sh`, the fuzzers) |
| Syntax extensions | #1475 | Above |
| Compile-time evaluation | TBD | Constant folding of number operators and of a constant `?:` condition |
| Garbage collector | A new GC (#38), allocator limits, accounting of auxiliary memory, a memory profiler | nfcast has its own mark-and-sweep collector ([ast.md](ast.md), "Values and the heap"); none of these |
| FFI completion | Redeclarations, constants, aggregates by value, 64-bit bit fields | No FFI |
| JIT enhancements | Table bump optimization, allocation sinking | Not applicable to nfcast's loop JIT |
| Pattern matching rewrite | Lua patterns only, fast when interpreted, no allocation, JIT-compiled | Lua patterns as Lua implements them; not rewritten |
| **Repurposed global+ scope** | Resolve module fields such as `math.abs` early, at load, to a constant (no more `local abs = math.abs`), behind a flag; "exposes misspellings like a linter"; "Subsequent writes do not affect the local copy" | **Yes**: `State::bind_globals`, `NFCAST_BIND=1`. See below |
| Instrumentation and debugging | VM instrumentation, dumps on assertions, introspection, fast breakpoints | The tier's counters, `NFCAST_TIER_DEBUG`, the JIT's sampling profiler |
| Unconfirmed | Loadable compiler modules, JSON serializer | No |

### Early binding of library fields

With `State::bind_globals` (or `NFCAST_BIND=1`), a read `g.name`, where `g` is a global, is resolved when the chunk is loaded:

- `g` must hold a table without a metatable at that time, and the chunk must not assign to `g` itself, to any field of it, or
  define `function g.f()`. A chunk that builds its own module table (`M = {} function M.f() end`) is therefore left alone.
- When `g.name` is not nil then, the read becomes that value, a constant: a later `math.max = f` does not change the code that
  was bound before it.
- When `g.name` is nil, the load fails with "unknown field 'name' in global 'g' (early binding)". That is the linter the
  roadmap mentions: `math.maxx` is caught before anything runs.
- A safe-navigation read (`g?.name`) and an assignment target are not bound. Neither is a first-level global (`print`).

The binding happens at the end of the parse (`Parser::bind_globals`). The values are kept alive through the function's
constants (`Proto::kvals`), and the inliner copies them to the function it inlines into.

It helps the tiers. A bound number (`math.pi`, `math.huge`, `math.maxinteger`) is a constant there. A bound call of a math
function the tiers run as an operation (`math.floor`, `ceil`, `min`, `max`, `abs`, `fmod`, `tointeger`, `sqrt`, `sin`, `cos`, `tan`,
`asin`, `acos`, `atan`, `exp`, `log`, and `ult` in the C tier; docs/notes/ast.md, "Native calls" and "Math functions") needs no
guard: the callee is a constant. The binding is no longer needed for the calls: the same functions are operations when they are
called through a local, an upvalue or a global that holds them (`local floor = math.floor`), and as the field `math.floor(x)` once
the field's node has settled, each with the binding as an entry guard. It is still needed for a number read as a field: a kernel
or loop that reads `math.pi` without it is refused. `tests/ast/tier.cpp` and `tests/ast/jit.cpp` check this.
`tests/ast/luajit/bind/bind.lua` runs with `NFCAST_BIND=1`, interpreted and with the tier. Other library functions bound this way
(`math.random`, `string.len`) are still calls that the tiers refuse.

## Garbage collection

### LuaJIT's plan

Issue #38 ("New Garbage Collector", 2015, labelled 3.0) says the 2.x collector "is essentially the same as the Lua 5.1 GC" and
points to a design on the old wiki, which describes "an arena-based, quad-color incremental, generational, non-copying,
high-speed, cache-optimized garbage collector". The wiki itself (wiki.luajit.org) is gone, and the Internet Archive was not reachable from
here. The design below comes from a mirror of the wiki (chrisfls.github.io/luajit-wiki, revision d4492a7, last edited by Mike
Pall on 2015-12-12). The page calls itself "very much a work in progress"; its sections on allocation, sweeping, strings, weak
tables and finalizers are headings without text.

- **Goals.** Fast, with high throughput. Incremental (not realtime) with low latency. Non-copying, because of the Lua/C API. Not
  concurrent, because Lua states are independent. An automatic generational mode. Allocator and collector integrated, with no
  plain linked lists. Metadata, huge objects and objects without pointers kept apart from the rest. Memory taken from and given
  back to the OS in big blocks.
- **Arenas.** Every arena has the same size, a power of two between 64 KB and 1 MB, and is aligned to it, so an interior pointer
  finds its arena's metadata by masking. 1/64 of each arena is metadata (1.5%). The data area is cut into 16-byte cells, and a
  block (an object) is one or more cells.
- **Bitmaps.** One block bit and one mark bit per cell, in two separate bitmaps. Block 1 / mark 0 is a white block, 1/1 a black
  block, 0/1 a free block and 0/0 the extent of the block before it. Allocating sets a block bit and marking sets a mark bit.
  Sweeping reads and writes only the bitmaps, so it brings no object back into the cache.
- **Huge blocks.** These sit outside the arenas, in multiples of the arena size. Their size and mark bits are kept in a hash
  table keyed by address.
- **Allocation.** A bump allocator that turns into a segregated-fit, best-fit allocator with bounded search when fragmentation
  grows (no details given).
- **Quad colour.** The gray state is split in two. A new object is light gray (gray bit set, mark bit clear), so storing into it
  needs no barrier. Marking makes it dark gray, which pushes it on a gray stack; traversal makes it black. A survivor turns white
  after the sweep, and a later store makes it light gray again by setting one bit, with no push. Objects without pointers go
  from white to black directly in the mark bitmap.
- **Write barrier.** It checks only the gray bit of the object stored into, "2 or 3 machine instructions", and the JIT can drop
  most barriers. A barrier that fires records the block in a small sequential store buffer. When the buffer overflows, it is
  emptied into per-arena gray stacks, and a priority queue of arenas, largest gray stack first, drives the marking.
- **Generational mode.** A minor collection traverses only new blocks and blocks that were written to. The sweep leaves black
  objects black before a minor collection, so old objects keep their marks. The collector switches into this mode when young
  objects die at a high rate, and back out when that stops being true.

The 3.0 roadmap (issue #1092) adds a public API for allocator limits, allocator hardening, counting auxiliary memory in GC pacing
(with a possible size parameter for `ffi.gc`), and a memory profiler. So far these are titles only. A 2023 branch by another
developer (achaulk/LuaJIT `ngc`, from #38's comments) uses "a type-segregated two-level dense bitmap arena allocator", bump
allocation for data that holds no pointers, and `mremap` for huge blocks.

### nfcast's collector, and what it took over

nfcast's collector is stop-the-world mark and sweep at safe points ([ast.md](ast.md), "Values and the heap"). Every object is
its own `malloc`, chained in one list, with a mark byte in its header. Three of LuaJIT's items cost little here and are done:

- **Auxiliary memory.** `State::adjust_bytes(delta)` counts memory the collector did not allocate. `State::host_bytes(h, n)`
  says that host object `h` keeps `n` bytes besides itself; they are subtracted when `h` is collected
  (`HostObject::gc_extra`). The pacing sees that memory, so a loop that drops host objects holding large buffers collects along
  the way instead of growing (`tests/ast/engine.cpp`, "memory accounting and limits": 200 objects of 1 MB each).
- **A memory limit.** `State::memory_limit` (`NFCAST_MEMORY_LIMIT=64M`) is a ceiling on the heap.
  - A safe point that finds the heap above it collects. If the heap is still above the limit afterwards, it raises
    "not enough memory", as Lua does: a plain string with no position, which `pcall` catches.
  - A single allocation that would take the heap past 1.5 times the limit raises the same error before taking the memory
    (`string.rep("x", 1 << 26)`).
  - The message itself is allocated with the limit off.
  - The collection threshold never goes past the limit.
  - `Stats::gc_oom` counts these errors.
- **The pause.** `State::gc_pause`, and `collectgarbage("setpause", n)`, which returns the previous value as Lua does. The next
  collection starts at `n` percent of what the last one left, 200 by default and at least 1 MB.

Table arrays already grew with `realloc`, which in glibc takes `mremap` for large blocks: the fix achaulk's branch needed for huge
blocks.

The arena design is the bigger step. It is worth doing, but it touches nfcast's whole heap:

- Size-segregated arenas with block and mark bitmaps would replace the per-object `malloc`, the 8-byte list link and the mark
  byte, and the sweep would become word operations on bitmaps instead of a walk over a linked list. This change can stay inside
  `nfcast_core.cpp`, as long as the layout of `Table`, which the C tier and the JIT read, does not change.
- Incremental and generational collection both need a write barrier on every store into a table, a cell or an upvalue. In nfcast
  those stores happen in the interpreter's nodes and also in the code that the C tier and the JIT generate. The quad-color
  scheme keeps the barrier cheap (newly allocated objects need none), but it still has to be added to all three.

## ffi

LuaJIT's FFI is its most used extension. nfcast has the part of it that needs no C types at run time. It is off by default,
because a script that has it can call any C function and read any address. `NFCAST_FFI=1`, or `State::allow_ffi` set before
`open_libs()`, turns it on.

```lua
ffi.cdef[[ size_t strlen(const char *s); int snprintf(char *buf, size_t n, const char *fmt, ...); ]]
print(ffi.C.strlen("hello"))                  -- 5
local buf = ffi.buffer(32)                    -- bytes the script owns, for C to fill
ffi.C.snprintf(buf, 32, "%d-%s", 42, "x")
print(buf:string())                           -- 42-x
local m = ffi.load("m")                       -- dlopen; a short name finds libm.so.6
m.fabs(-2.5)
```

The prototypes are read and called by `lib/ffi/nfcffi_cdef.hpp`, which nfcpoly also uses ([poly.md](poly.md), "ffi"); no compiler
runs, unlike nfcffi ([ffi.md](ffi.md)).

- **Declarations.** `ffi.cdef` reads function prototypes, `typedef`s and opaque `struct S;`. Comments, preprocessor lines,
  qualifiers and `__attribute__` are skipped.
  - Types: the integer types (`bool`, `char`, `short`, `int`, `long`, `long long`, unsigned forms, `size_t`, `int8_t` to `uint64_t`,
    `intptr_t`, ...), `float`, `double`, and pointers. A function-pointer or array parameter is a plain pointer.
  - Refused with a message: struct definitions, structs or unions by value, and `long double`.
- **Calls.** `ffi.C.name` looks the function up with `dlsym(RTLD_DEFAULT)`, the first time it is used, and keeps the function in
  `ffi.C`. `ffi.load(name)` gives a namespace of its own.
  - A call converts each argument by its declared type, and an extra argument of a variadic function by C's default promotions.
  - Accepted arguments: integers, floats, booleans, strings (a NUL-terminated copy for the duration of the call), `nil` (NULL), a
    buffer, or an integer address for a pointer.
  - Results: integers (a `uint64_t` past 2^63 wraps, as LuaJIT's 64-bit integers do), floats, booleans, a string for `char *`, an
    integer address for any other pointer, and `nil` for NULL.
  - A wrong argument kind is a "bad argument" error, and so is a wrong argument count.
- **The call itself** (x86-64 System V) goes through one variadic function pointer that passes 6 integer registers, 8 SSE
  registers and 16 stack words. The arguments are sorted into those slots by class, in order, exactly as the ABI assigns them, so
  the same call serves every prototype of up to 6 integer and 8 floating arguments, plus 16 more on the stack:
  - a non-variadic callee ignores `al` and the extra stack words;
  - a `float` travels in the low half of its register;
  - a variadic callee finds `al` set.

  It gives the same results built by g++, by nfcxx's gcc back end and by Path B.
- **Buffers.** `ffi.buffer(n)` (zeroed) or `ffi.buffer(s)` (the bytes and a NUL) is a host object with `size`, `address`,
  `string([n])` (up to the first NUL, or n bytes), `get(i)` and `set(i, byte)`. Its bytes count in the collector's pacing
  (`State::host_bytes`). `ffi.string(buffer or address [, len])` reads memory.
- **Not done:** cdata (typed pointers, `ffi.new`, struct fields, arithmetic on 64-bit boxed integers), callbacks, `ffi.cast`,
  `ffi.typeof`, `ffi.metatype` and `ffi.gc`. A redeclaration after a function was first used does not reach `ffi.C`, which keeps
  the first one; LuaJIT refuses redeclarations altogether. Calling through the C tier and the JIT is an ordinary call of a native
  function: nothing is inlined.

Tests: `tests/ast/luajit/ffi/ffi.lua`, which `tests/ast/run.sh` runs with `NFCAST_FFI=1`, interpreted and with the tier. It
calls the C library and libm (`strlen`, `snprintf` with integer, string and double extras, `memset` into a buffer, `strchr`
results as strings, `strtoull`'s wrap, `sqrtf` and `fmaf` with floats), and checks the error messages.

## Not done, and possible next steps

- The arena allocator with bitmaps, then generational collection (above).

- Safe navigation in the tiers, which would need a table (or nil) in a hidden slot; `??`, keyed compound assignment and `...name`
  reads are lowered (above, "The tiers"). The kind of a vararg is an entry guard in the C tier, not part of a loop's signature, so
  a function called with an integer first and a float later keeps one version and interprets the other calls.
- More library functions in the tiers: the math functions are operations now (docs/notes/ast.md, "Native calls"); `math.log` with
  a base, `math.modf`, `math.random` and everything outside `math` are still refused.
- LuaJIT 2.1's `goto` and labels, which nfcast also lacks as a Lua 5.4 feature.
- In the tiers (docs/notes/ast.md, "Limits" and "Table elements"): stores into tables in the C tier, which would need a way to
  undo them when a run is abandoned. The JIT's machine code appends and grows tables and has safe points now, and a loop has up
  to four versions of its code (docs/notes/ast.md, "Allocation and safe points" and "Versions"). It makes tables with constructors
  and keeps each in a frame slot, and it reads and writes fields ("Tables made in the loop", "Fields"); a string or a closure made
  in a compiled loop is still refused.
- From the roadmap: the pattern-matching rewrite and a JSON module could be done in nfcast's library. The rest belongs to
  LuaJIT's own implementation.
