# Switch lowering in Path B

How the SSA emitter (`scripts/pathb-ssa-qbe.rb`, the default driver route) lowers a `switch`. The design follows GCC's
switch lowering, described in https://xoranth.net/gcc-switch/ (the cluster, bit-test and decision-tree rules, and the
thresholds below). GCC's `gcc/tree-switch-conversion.cc` is the reference for the details.

## Stages

1. **Clusters.** Case values in order. Adjacent values with the same target merge into one range `[lo, hi, target]`
   (`switch_ranges`). Fallthrough blocks that only `br` on are skipped first when the block they reach has no phi
   (`switch_forward`), so labels of one body share a target.
2. **Bit tests** (32-bit operands only; a QBE shift count is a 32-bit value; `switch_items`). A run of ranges within a
   window of 31, reaching at most three targets, is one item when it is worth it, GCC's rule:
   - one target: at least 3 case labels,
   - two targets: at least 5,
   - three targets: at least 6.
   The leaf tests the window, `x - lo <=u span`, then `(mask >> (x - lo)) & 1` for each target in turn; the last failing
   test goes to the default.
3. **Balanced decision tree** (`switch_tree_node`). With four or more items, or any bit-test item, each inner block
   splits at the lower bound of the middle item. Leaves test `x == v`, or `x - lo <=u hi - lo` for a range.
4. **Chain.** Three or fewer items with no bit test keep the linear chain of equality tests (`switch_chain_lines`); it
   is cheaper than a tree of that size.

## Phi predecessors

A phi names one predecessor block per incoming edge. A tree sends several jumps to the default, and to a target that
several leaves reach. Such a target that has a phi is entered through one trampoline block (`.jN`), which jumps on, so
the phi keeps a single predecessor.

## Jump tables

A dense switch (a 32-bit operand, at least five case labels, a span of at most eight entries per label, at most 1024
entries) lowers to QBE's `jtab`: `jtab (x - lo)` with one block per slot. Each slot jumps to one shared block per target,
so a target has one predecessor in the IL and a phi names that block. Holes and out-of-range values go to the default.
QBE checks the count and dispatches through a table: on x86-64 Linux one of 32-bit distances from the table to the blocks
(`.rodata`, no relocation at load time), else on amd64 one of relocated addresses. QBE's other targets refuse `jtab`;
`tools/pathb-cg` has it for all of its targets, so only `NFCXX_PATHB_CODEGEN=qbe` gives a decision tree there (`Qbe.jtab`).

## A 64-bit operand

A switch on a 64-bit operand with the same density (at least five labels, a span of at most eight entries per label, at
most 1024 entries) is the same table behind one range test: `x - lo` compared unsigned with the span in 64 bits, out of
range to the default, then the low 32 bits index the table (`switch_jtab_lines` with `wide`). A value with a high bit set
cannot reach a slot, and one below `lo` wraps to a large unsigned value. This is the `goto *p` of a computed-goto
interpreter (`pathb-computed-goto.md`: the label id as a pointer-sized integer); before it, erts's emulator loop (about 500
labels) dispatched through a tree of about ten compares. `tests/c/switch_long_jtab.c`.

## Not done

- **Probability-weighted splits.** GCC balances its decision tree by profile probability; ours balances by item count.


## Tests

- `tests/pathb-qbe/cases/switch_tree.cpp`: dense, sparse, merged runs, unsigned, narrow signed, wide, enum,
  fallthrough with a default that has a phi, a switch in a loop.
- `tests/pathb-qbe/cases/switch_bits.cpp`: bit-test groups, three targets with gaps, a group inside a larger tree,
  fallthrough.

Both compare against the gcc backend.
