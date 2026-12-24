- mrbbc: `min`/`max`/`minmax` with a count or a block, `minmax_by`, `one?` with a block or a pattern, `each_entry`, `chunk_while`,
  `cycle`, `flatten(n)`, `permutation`, `fdiv`, `digits`, `pow(n, mod)`, `Proc#curry`, `>>` and `<<`, and Method objects of
  builtins (`5.method(:+)`). A bare `super` works in blocks of any depth, `super()` in a `define_method` body, and
  `mrbc_rb --mruby41` compiles a `**nil` parameter.
- mrbbc: an exception class with its own `message` or `to_s` can be raised by its class, `message` calls `to_s`, and an uncaught one
  prints its own text; a method defined on `Object` no longer hides an exception's or a core value's builtin of the same name.
