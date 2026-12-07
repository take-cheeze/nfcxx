- The Ruby emitter (`bc2cpp/tools/mrbc_rb`) compiles mruby 4.1's brace-less interpolation, `"#@ivar"`, `"#@@cvar"` and
  `"#$gvar"`, when asked: `MrbcRb.with_options(embedded_vars: true)`, or `bin/mrbc_rb --mruby41`, which turns on both 4.1
  language additions the emitter covers (`it` as with `--it-param`, and this). Each literal compiles to the bytes of its
  `#{...}` form, as mruby 4.1.0's mrbc does; without the option the text stays plain, byte for byte the pinned fork's mrbc.
  bc2cpp's `--backend=mrbbc` and the Discourse census turn it on (CRuby interpolates too). New
  `bc2cpp/tools/mrbc_rb/embedded_vars_test.rb` (with `MRUBY41=<bin dir>` it also runs the `.mrb` on a mruby 4.1 build) and
  `tests/bc2cpp/mrbbc_embedded_vars.rb` (mrbbc programs against CRuby).
