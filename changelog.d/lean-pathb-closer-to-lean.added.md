- lean-pathb: lowered code closer to Lean's. Calls of functions that only return scalars keep their results in
  registers, a dying constructor's cell is reused by the next one of its size (reset/reuse), `arr[i]?` matched at
  once needs no Option cell, comparisons branch directly, constructor matches trust the typed IR for their shape
  tests, and small scalar predicates such as `isSpace` are inlined (`thread_local_init.ir`: 317 → 244 ms,
  Lean 229 ms; `eval_order_calls.ir`: 2.79G → 1.80G instructions, Lean 1.58G). Closure calls go through a
  per-module function table, capture-free closures are shared, switches on a constructor tag use the raw tag, empty arrays start with room for a few pushes, and medium strings come from cell pools:
  the self-hosted checker is now faster than the lake build on every command over all goldens (check 1578 vs
  1793 ms). `docs/notes/lean-pathb.md`.
