- Lean frontend: an IO action that is only calls and Nat arithmetic ran its calls twice (its unboxed twin started the
  function again after a call that returned no small Nat), so a recursive one wrote each line 2^depth times. An IO
  action is no longer marked `(unboxed)`.
