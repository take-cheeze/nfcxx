- nfcast-js: the interpreter keeps its program counter in a register, a plain call returns after one test, and `i++` before
  a jump, `v++` whose value is used, `a[1]`, `this.m()` and `x === y` before a branch are one instruction each. Calls,
  methods and closures take about a fifth less time.
