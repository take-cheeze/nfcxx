- mrbbc: the calls of a function that pass no block (and the other nil operands of runtime calls) share one slot of its
  frame, which is nil from the function's entry, instead of a slot each set to nil before the call. The Wio Terminal
  world is about 12 KB smaller, and frames lose a slot per such call.
