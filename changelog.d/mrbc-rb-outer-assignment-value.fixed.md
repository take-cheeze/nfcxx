- Scripts compiled natively (`mrbc_rb --mruby41`, bc2cpp and mrbbc): the value of an assignment to a variable outside the block
  is the assigned value. In `xs.each { |v| out = f(out, last = v) }`, `f` was given nil. mruby's own `mrbc` has the bug, so
  `mrbc_rb` without `--mruby41` still writes the same bytes.
