- mrbc_rb --mruby41 (mrbbc's route) compiles several statements in an interpolation, non-ASCII method names, `break` of a general value,
  `retry` in value position and `**nil`.
- mrbc_rb --mruby41 compiles constant patterns (`Const[...]`, `Const(...)`) and a leading dot after `$1` / `$~`.
- mrbc_rb --mruby41 compiles `super(a, ...)` and `super(...)`.
- mrbc_rb --mruby41 compiles Regexp literals as `case`/`in` patterns, and a `def` of more than 31 keyword parameters (it takes `**` and
  assigns each local from it, with the missing and unknown keyword errors).
- mrbc_rb --mruby41 compiles pins of instance, class and global variables, of expressions and of an enclosing scope's locals.
