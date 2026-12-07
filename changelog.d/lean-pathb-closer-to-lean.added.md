- lean-pathb: lowered code closer to Lean's. Calls of functions that only return scalars keep their results in
  registers, a dying constructor's cell is reused by the next one of its size (reset/reuse), `arr[i]?` matched at
  once needs no Option cell, comparisons branch directly, constructor matches trust the typed IR for their shape
  tests, and small scalar predicates such as `isSpace` are inlined (`thread_local_init.ir`: 317 → 244 ms,
  Lean 229 ms; `eval_order_calls.ir`: 2.79G → 1.80G instructions, Lean 1.58G). `docs/notes/lean-pathb.md`.
