- mrbbc: smaller methods in the size-bound builds (`--no-rt-direct`, `--no-enter-inline`, `--no-ic`): one runtime call enters and
  binds a block, one takes a pending return and leaves the frame, an attribute reader or writer is one tail call, and `h[:name]` and
  `x == :name` are one call each.
- mrbbc: `--int-inline-in=FILE` keeps the inline small-integer path of the operators in the methods FILE names, as
  `--recv-guards-in` does for the receiver guards.
