- Lean frontend: `Id.instMonad` handed to a function that is generic in its monad is built as a value, like the
  `StateM` one, and so is a field projected out of it. An `Except` or `Option` dictionary handed to such a function
  has no value: that is refused at export now (`tests/lean-pathb/diff/Refused.lean`), where the program used to be
  built and stop with "projection of a non-constructor".
