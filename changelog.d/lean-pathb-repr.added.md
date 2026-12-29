- Lean frontend: `repr` is lowered. The exporter takes Lean's own `Repr` instances, `Std.Format` and its pretty
  printer, so the text and its line breaks are Lean's (`tests/lean-pathb/diff/Show.lean` compares them with
  `lean --run`). What was missing was general: `modify f` applied to its state, a `StateM` `Monad` dictionary
  handed to a function that is generic in its monad (built as a value now), `++` at any `Append` instance that is a
  value, `==`/`!=` on `String.Pos`, lifted lambdas of a generic imported definition in the second export, and in
  `lean_lower` a callee with a unit constant inlined into an unboxed function. `repr` of a `Float` is still refused.
