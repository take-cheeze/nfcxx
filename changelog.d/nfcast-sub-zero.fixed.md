- nfcast: `x - 0` with an integer constant zero gives `0.0` for `x = -0.0`, as Lua 5.4 does (its compiler codes the
  subtraction of a small integer constant as an addition), in the interpreter, in the
  tiers and in a dumped chunk. `math.fmod(nil, nil)` names argument #2 on every back end (the order of two checks in one argument
  list was the compiler's), and `table.move` checks
  its numbers before its tables. `tests/ast/cases/sub_zero.lua`, `tests/ast/cases/lib_arg_order.lua`.
