- mrbbc lowers more of `define_method`: a body's `&blk` parameter (the block of the defined method's call), `super(args)`
  (the superclass method of the defined name, from the class define_method defined it on), a zsuper (CRuby's
  RuntimeError), `yield` and `block_given?` (of the method the body was made in, as CRuby's) and a `break` in the body,
  which leaves the defined method. The defs of a `Class.new { }`, `Class.new(superclass) { }` or `Struct.new(:a) { }`
  block are methods of the new class (the block runs with it as self, with its own default visibility), `def obj.m` is
  lowered in methods and blocks, and `obj.singleton_class.alias_method(new, old)` of run-time names aliases obj's singleton
  method. A class `Class.new` made and a local holds no longer hides the builtin `Class`. New runtime functions:
  `mrbbc_dm_super`, `mrbbc_dm_zsuper`, `mrbbc_class_new_blk`, `mrbbc_class_exec`, `mrbbc_def_in_block` and
  `mrbbc_alias_singleton_dyn`. The Discourse census goes from 15156 refusals (mrbbc's own 1026) to 15132 (1020).
