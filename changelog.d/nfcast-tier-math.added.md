- nfcast tiers: the math library functions are operations in compiled code. `math.floor`, `ceil`, `min`, `max`, `abs`, `fmod`,
  `tointeger`, `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `exp`, `log` (and `ult` in the C tier) compile in kernels, in loops
  taken over by the C tier and in the JIT's loops, called as fields bound at load (`NFCAST_BIND=1`), through a local, an upvalue or a
  global that holds the function (`local floor = math.floor`), or as the field `math.floor(x)` itself; the binding is an entry guard.
  The results are the interpreter's, the kinds included: a float that `floor` cannot make an integer of abandons the run (C tier) or
  leaves the code for the rest of the iteration (the JIT's new FINISH site). `tests/ast/bench/mathfn.lua`: 2.7 s interpreted, 0.12 s
  in the C tier, 0.32 s in the JIT alone (docs/notes/ast.md, "Native calls" and "Math functions").
