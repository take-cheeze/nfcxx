- mrbbc lowers `instance_exec(args) { }` (literal blocks and block values, a splat of arguments, self calls), a `def` in
  an `instance_eval`/`instance_exec` literal block (a singleton method of the receiver, as CRuby's), `class_eval`,
  `module_eval`, `class_exec` and `module_exec` of block values on any class or module, a self call's `class_eval(string)`
  (the run-time NotImplementedError of a closed world), `to_enum(:m, args).each { }` and `enum_for` (the each calls `m` and
  gives its return value, as CRuby's Enumerator#each, instead of the collected Array), a constant assigned in a block (a
  constant of the block's lexical scope, CRuby's cref), and `obj.singleton_class` as the receiver of `remove_method`,
  `class_eval` of a block of defs, and `define_method` (also through `send`). New runtime functions: `mrbbc_instance_exec`,
  `mrbbc_eval_blk_val`, `mrbbc_enum_each`, `mrbbc_setconst_lex` and `mrbbc_remove_singleton`. The Discourse census goes from
  14620 refusals in 4932 functions (mrbbc's own 810) to 14599 in 4919 (803). Two ensures in one function stay refused.
