mrbc_rb: with `--mruby41`, a `def f = expr` keeps the register of its block, so `"a" + super` and `"a" + yield` in it no longer take the String for the block.
