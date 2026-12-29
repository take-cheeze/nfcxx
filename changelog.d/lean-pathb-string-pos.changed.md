- Lean frontend: arithmetic on `String.Pos` is lowered to the Nat operation where its instance is applied
  (`instHSubPos`, `instHAddPosChar`), instead of building the closure of the instance and applying it. Lean's
  `String.splitOn` subtracts two positions for every character it reads, so a call into the proved arithmetic
  (`lean/Arith`), which is mostly text, takes 35-38% fewer instructions (100,000 varied requests: 12.58 to 7.80
  billion; 100,000 repeated ones: 7.37 to 4.77 billion), with the same answers.
