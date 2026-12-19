# Scalar replacement of aggregates in Path B SSA (design)

Status: **design only, not implemented.** The existing promotion (`docs/notes/pathb-ssa.md`, step 2) handles scalar
slots. This note scopes the SROA extension that would promote aggregate slots field by field.

## The problem

The Rust frontend lowers every MIR local to a `(slot ...)`, and a Rust struct, tuple, enum or fixed-size array is
one aggregate slot. Path B's SSA pass promotes a slot only when `scalar_type?` holds (`AGG_HEADS` = struct, union,
array, fn are excluded), and `scan_slot_uses` marks a slot unusable at its first access that is not a bare `load` or
`store` of it. So an aggregate slot stays in memory even when every access is a constant field path
(`var7.1.0`, `(*var7.0)`), and QBE then keeps it too. On the hash benchmark the stack traffic (`store*`, `load*`,
`blit` and one `alloc` per local) is about 40% of the ops, and most of it is aggregate slots.

## The change

Promote a slot field by field when its accesses are all through a constant path.

1. **Field paths.** In `scan_slot_uses`, an access of a slot through only constant wrappers (a `field`/`offset` of a
   constant index, an `index` of a constant index, a `deref` whose base is a pointer field) is recorded as a path
   (`var7` -> `[1, 0]`) instead of marking the slot bad. A `deref` of a field that holds a pointer is a load of that
   pointer field, then an access through the loaded value: the pointer field is promoted and the pointee stays in
   memory (or is another slot, promoted separately).
2. **Leaves.** The set of accessed paths of a slot splits it into leaves: a path that no other path extends is a leaf,
   typed by the slot's type at that path (`field_offset_and_type` already computes offset and type). A leaf is
   promoted when its type is scalar and every access of it is a load or store of that type.
3. **Names.** A leaf's SSA variable is `slotvar#<slot>.<path>` (a name no register uses), declared in
   `@types` with the leaf's type, and it takes part in phi placement like a `set` variable: `def_sites` adds a site
   for a store to the leaf, and the frontier walk is unchanged.
4. **Visitors.** `visit`'s `store` case pushes the leaf's name instead of the slot, and `promoted_load` resolves a
   `load` of a field path to the leaf's name. A `let` of a load of a promoted leaf becomes a `set`/substitution as
   for scalar slots today.
5. **Output.** `ssa-promoted` lists the slots all of whose leaves are promoted (the slot is removed from the
   `(slot ...)` declarations); a partly promoted slot stays declared, and its unpromoted leaves are still memory.
6. **Budget.** As with setjmp, cap the total number of leaves (`@cfg.size * leaves`), since phis cost blocks times
   leaves.

## Why it may not pay

A leaf only promotes when its address never escapes. In the hash benchmark most aggregates are passed to
`&mut self` methods, so their address does escape and they would stay in memory. The synthetic scalar benchmark
would gain more than real code. Measure on `tests/pathb-ssa/run.sh`, the Rust suite and the hash benchmark before
keeping it.

## Alternatives with a better risk/return

- The gap to rustc is mostly devirtualization and cross-function inlining, which live in mrustc's inliner, not in
  Path B (`take-cheeze/mrustc#12` keeps `#[inline]` and honours it).
- The lowerer already clears slots with typed stores instead of `memset` (nfcxx #2701, #2709), which is what lets
  QBE promote the scalar slots that do not escape.
