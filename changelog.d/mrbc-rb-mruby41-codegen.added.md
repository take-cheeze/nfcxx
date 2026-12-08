- `bin/mrbc_rb --mruby41` (`MrbcRb.with_options(mruby41: true)`, `run_mrbc(..., mruby41: true)`) also applies mruby 4.1's
  codegen fixes: a bare `nil?` as an if/unless condition tests self (the fork tests nil, #6874), `[*a] in [1, 2]` and
  `case [*a]` are matched at run time (the fork decides them from the literal's element count, #6854), and double-quoted
  and interpolated string literals are value patterns (#6830). Off, the bytes are the fork's as before. bc2cpp's
  `--backend=mrbbc` compiles with it. New `bc2cpp/tools/mrbc_rb/mruby41_test.rb` (with `MRUBY41=<bin dir>` it also runs
  the `.mrb` on a mruby 4.1 build).
