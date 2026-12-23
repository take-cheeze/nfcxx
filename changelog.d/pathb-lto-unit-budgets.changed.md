- `-flto` on Path B: in the merged module each unit has an inlining budget of its own, and the calls inside a unit are
  inlined before those between units, as in `-flto=thin`. Lua's `table.sort`, 17% slower with `-flto` before, is as fast as
  without it; the code is 4% larger. `NFCXX_LTO_UNIT_BUDGETS=0` for one budget.
