# Computed goto on Path B (label addresses, `goto *p`)

GNU C's `&&label` and `goto *expr` (EDG: a `ck_address` constant of kind `abk_label`, and `stmk_assigned_goto`) used to be
refused: `(unsupported stmt assigned_goto)`. Lua's lvm.c (`LUA_USE_JUMPTABLE`) is the case that needed it.

## Lowering (be/nfcxx_ir.c)

QBE has no label values, so a label address is not a code address:

- `&&label` is a small nonzero integer, the label's id (`ir_label_id`, module-wide, in order of first use), typed as the
  pointer: `(const (ptr void) 3)`. In a static initializer (`static const void *tab[] = {&&a, &&b}`) it is
  `(scalar OFF (ptr void) (const (ptr void) 3))`. An id is stored, copied and compared like any pointer.
- `goto *p` is `(p2i unsigned_long p)` and a `(switch ...)` over the ids of the address-taken labels of the function
  (`a_label.address_taken`), each case a plain `(goto "L")`, the default `(unreachable)`. So every other pass (SSA,
  structurizer, QBE) sees ordinary gotos and switches. A jump to a label that is not address-taken is not possible, as in gcc.
- Not covered: label differences (`&&a - &&b`, `ck_label_difference`) and `&&label + n` stay unsupported; a label address
  that crosses a function (nested functions, statement expressions) is not meaningful.

## A phi with more than 63 predecessors

Every `goto *` of an interpreter is a switch over all its labels, so a label such as Lua's `ret` is reached from 80 blocks and
its phi has 80 arguments. QBE reads at most 63 (`NPred` in parse.c: "too many arguments"). `split_wide_phis`
(scripts/pathb-ssa-qbe.rb) gives such a block's predecessors in groups of 48: each group jumps to a new block that merges
the group's values with a phi and jumps on, and the block's own phi reads one value per group.

## Trailing `T m[1]` members

With `lstring.c` running, the first check that fired was `(bounds I 1)` on `getshrstr(ts)[l] = 0`: Lua's `TString.contents` is
`char contents[1]`, the pre-C99 flexible array member. gcc treats a trailing array of any size as flexible
(`-fstrict-flex-arrays=0`), so the front end no longer bounds-checks a subscript of the last member of a struct when that
member is `T[1]` (`[]` and `[0]` already had no bound).

## Tests

- tests/c/computed_goto.c: a dispatch table, a label address in a local, a pointer compare, a backward `goto *`.
- tests/c/wide_phi.c: a join of 70 predecessors (fails in QBE without the grouping).
- tests/realworld/run_lua.sh and run_lua_make.sh now run gcc and Path B (the QBE-ONLY markers are gone).
- A function with 16 or more address-taken labels gets one shared dispatch switch instead of one switch per `goto *`
  (`ir_assigned_goto`, `ir_assigned_goto_tail` in be/nfcxx_ir.c): each `goto *p` stores the label id in a slot (`$"agd"`) and jumps
  to `(label "__agd")` at the end of the function, which switches on it. QuickJS's `JS_CallInternal` (about 250 `goto *`, 250
  labels) had 60,000 edges and QBE ran out of memory; now `quickjs.c` builds in about 100 s (tests/poly/run.sh, poly.md).

## The dispatch of an interpreter loop (2026-12-24)

Lua's `luaV_execute` (82 handlers) was up to ten times slower than gcc's. Lua 5.4.9 on x86-64 Linux at `-O2`, before this
work, after its first and its second part, and gcc 13 (three short scripts; instructions from callgrind, for smaller ones):

| | before | first part | second part | gcc |
|---|---|---|---|---|
| `fib` | 0.25 s | 0.076 s | 0.068 s | 0.059 s |
| a loop of float arithmetic | 1.33 s | 0.223 s | 0.194 s | 0.138 s |
| a loop over a table | 0.41 s | 0.139 s | 0.121 s | 0.092 s |
| `fib(18)`, whole process | | 4.44 M | 3.69 M | 2.77 M |
| a float loop, whole process | | 55.5 M | 47.3 M | 34.9 M |
| text (`size`) | | 355,787 B | 258,948 B | 261,125 B |

What closed most of the gap:

- The shared switch selects on the low 32 bits of the label's id, so the table has one range test, not two.
- The values that the loop's head carries: "A declaration starts a new value" in docs/notes/pathb-ssa.md.
- QBE's register allocator takes the dispatch block first, then the blocks that many handlers jump to on their way to it
  (`dispatchfirst` in rega.c). Each handler then takes and leaves the registers the dispatch has. Before, each made its own
  choice, and shuffled up to five values on the way in and on the way out.
- At a branch, the registers wanted by the successor that makes no call count first. The other wants the registers that a
  call saves for what lives across it, and its moves are better made on the way to the call.
- Volatile loads (Lua's `trap`) are loads, not calls.

The second part is mostly about size, which had been 36% over gcc's:

- The switch is on the index of the table, not on a number loaded from it (`direct_dispatch`, docs/notes/pathb-ssa.md).
- Null checks that the access behind them decides are the processor's (docs/notes/pathb-ssa-qbe.md): 25 KB.
- C functions are inlined up to 1.2 times the module's size (`--max-plain-growth`, docs/notes/pathb-ir-passes.md): 38 KB.
- Jump tables of 32-bit distances, shifts for signed divisions by powers of two and for pointer differences, compares and bit
  tests of a field in memory, and no extension of a value whose upper half is known to be zero (scripts/qbe-amd64.patch).
- In a loop, the side of a branch that makes a call counts as unlikely: it is placed at the end of the function, and counts
  less when registers are given out.

What is left against gcc: the table's range test (gcc jumps to the label's address, which it does not check), and values
that are stored when they are made, for a call on an unlikely way.

A copy of the dispatch in each handler, which gcc makes, was measured and left out: see
docs/notes/pathb-rejected-optimizations.md.
