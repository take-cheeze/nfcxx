- nfcast tiers: table elements read by compiled code. The C tier reads the array part of a table it is given (`s = s + t[i]`,
  `a[i] * b[i]` in a kernel that takes the tables, in a loop that is taken over, through an upvalue or a global): the element is a
  number of either kind, and a hole, the hash part or another kind of value abandons the run; it stores nothing. The JIT reads an
  element into a local (`s = s + a[k]`, `local x = a[k]`), which it refused: the read is a guess of the kind with a FINISH site,
  and an integer element beside a float operand is converted. `tests/ast/bench/tables.lua`: 0.93 s interpreted, 0.23 s in the C
  tier, 0.29 s in the JIT alone (docs/notes/ast.md, "Table elements in the C tier" and "Table elements").
