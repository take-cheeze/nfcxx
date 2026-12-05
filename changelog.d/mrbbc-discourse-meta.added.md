- mrbbc lowers the metaprogramming self calls Discourse's `lib/` uses: `define_method` and `define_singleton_method` with a
  literal block or a block value (in class bodies, their blocks, `class << self` bodies and methods, with the body's
  default visibility, keyword parameters, a lambda's arity, and a `return` that returns from the defined method), `proc { }`,
  `block_given?` in a block of a method, `alias_method` in methods and blocks, and keyword arguments of `send`,
  `__send__` and `public_send` (of a literal, computed or splatted name). A program that makes method names at run time
  has its send-family calls of other names looked up at run time. New runtime functions: `mrbbc_define_method`,
  `mrbbc_dm_call`, `mrbbc_dm_kw`, `mrbbc_splat_argv_name` and `mrbbc_splat_name_argc`. The Discourse census goes from
  15291 refusals (mrbbc's own 1146, mruby core 1126) to 15165 (1035, 1024).
