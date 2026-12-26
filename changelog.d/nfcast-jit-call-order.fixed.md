- nfcast's loop JIT read the length of a table before the call on its left ran (`f(i) + #t`, where `f` appends to `t`), so the sum had
  the old length. An operation whose right operand reads a table after a call in its left one is now left to the interpreter.
