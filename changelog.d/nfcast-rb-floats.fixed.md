- nfcast-rb runs the lowering's newer IR again: `double` registers and the Float operators (`fadd`, `fsub`, `fmul`,
  `fdiv`, `lt.f`, `le.f`, `i2f`), runtime calls with a `double` argument, `cdiv` and `crem`, globals initialized with the
  addresses of others, and labels inside the branches of an `if`.
