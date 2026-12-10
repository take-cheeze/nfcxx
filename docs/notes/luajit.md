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
- **Not compiled.** `??`, safe navigation, a compound assignment that needs a hidden slot and a `...name` read (VaIndexNode).
  Both tiers refuse them because they do not lower BindNode, TempNode and VaIndexNode, and the interpreter runs them. This is the
  place to start if such loops turn out to be hot.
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

It helps the tiers. A bound number (`math.pi`, `math.huge`, `math.maxinteger`) is a constant there. A bound `math.sqrt(x)` or
`math.abs(x)` is an operation rather than a call: in the C tier, `sqrt` or `fabs` or `nfcr_iabs`; in the JIT, `sqrtsd`, a cleared
sign bit, or a negation. Without the binding, a kernel or loop that reads `math.pi` or calls `math.sqrt` is refused.
`tests/ast/tier.cpp` and `tests/ast/jit.cpp` check this. `tests/ast/luajit/bind/bind.lua` runs with `NFCAST_BIND=1`, interpreted
and with the tier. Other library functions bound this way are still calls that the tiers refuse.

## Not done, and possible next steps

- `??`, safe navigation, keyed compound assignment and `...name` reads in the C tier and the JIT, which means lowering BindNode,
  TempNode and VaIndexNode. In the JIT the first two would be a store and a load of a frame slot.
- More bound library functions in the tiers (`math.floor`, `math.min`/`max`, `math.sin` and the like).
- LuaJIT 2.1's `goto` and labels, which nfcast also lacks as a Lua 5.4 feature.
- From the roadmap: the pattern-matching rewrite and a JSON module could be done in nfcast's library. The rest belongs to
  LuaJIT's own implementation.
