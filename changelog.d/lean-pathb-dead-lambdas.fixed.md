- Lean frontend: `++` and `+` inside the lambdas of a long `do` block (or of any function beside a generic
  definition of its module) are lowered. They were refused with "non-String/List HAppend" or "an instance that is
  not a known constant": the second export kept the lifted lambdas of the first, which nothing calls and whose
  instance parameters no call site names. Such lambdas are left out. `instParams` is a fixed point now, and a
  parameter that any reference gives a run-time value is no longer taken for the instance the other references
  pass. `repr` is still refused (`Std.Format`).
