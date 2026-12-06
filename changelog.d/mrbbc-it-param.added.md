- mrbbc compiles CRuby 3.4's implicit block parameter `it`. The Ruby emitter (`bc2cpp/tools/mrbc_rb`) has an opt-in
  option, `MrbcRb.with_options(it_param: true)` or `bin/mrbc_rb --it-param`, that compiles a block whose parameter is `it`
  as the block `{ _1 }` (one required parameter; a local variable named `it` or `self.it` is unchanged, as in CRuby);
  without it `it` stays the method call the pinned mruby fork's mrbc compiles, byte for byte. bc2cpp's `--backend=mrbbc`
  (and so `script_world/mrbbc_build.rb` and the Discourse tests) and the Discourse census turn it on; the C++ route and the
  `BC2CPP_MRBC_RB=verify`/`snapshot` checks do not. The census's largest single refusal is gone: 15291 refusals to 15082,
  193 files of Discourse's `lib/` lowered without one (182 before). New `tests/bc2cpp/mrbbc_it_param.rb` compares `it`
  programs with CRuby and `bc2cpp/tools/mrbc_rb/it_param_test.rb` checks the option on and off.
