- mrbbc lowers `Data.define(:a, :b)` with or without a block (CRuby 4.0's Data: keyword and positional `new` with its
  missing/unknown keyword and argument count ArgumentErrors, readers, frozen instances, `==`, `eql?`, `hash`, `to_h`,
  `members`, `with`, `inspect`, super into those builtins from a method of the class, and subclasses), the literal block of
  `Module.new`, and `class_eval`/`module_eval`/`class_exec`/`module_exec` blocks on a program class or module (a constant
  or self in a class body): the defs of such a block are methods of the receiver (with the block's own default visibility
  and module_function mode), and constants in the blocks resolve lexically as CRuby's do. A constant naming an anonymous
  class inside a named class gives it its full name; Struct and Data subclasses keep the members; `eql?` lowers for any
  receiver; FrozenError is rescuable. New runtime functions: `mrbbc_eval_blk`, `mrbbc_data_define`, `mrbbc_data_member`,
  `mrbbc_data_members`, `mrbbc_data_with`, `mrbbc_super_builtin` and `mrbbc_eql`. The Discourse census goes from 15132
  refusals (mrbbc's own 1020; 116 TDEFs in blocks) to 15012 (1005; 76).
