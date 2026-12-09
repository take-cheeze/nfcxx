- nfcast-rb's interpreter is 1.3 to 2.4 times faster (`fib_loop` 0.33 s to 0.14 s, mruby 0.05 s): a function's statements
  are linked and tail-call each other (a backward goto is the one place a loop returns to the loop of `exec_top`), the
  commonest statements are templates over the expression they evaluate, calls of the runtime go through a pointer of
  their own arity with their arguments read in place, and each function's IR is rewritten before its nodes are made
  (constant and single-use registers substituted, constant `if`s dropped). `tests/nfcast-rb/bench.sh` times it against
  mruby (docs/notes/nfcast-rb.md, "Speed").
