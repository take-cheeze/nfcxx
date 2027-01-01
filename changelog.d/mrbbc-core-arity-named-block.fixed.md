- mrbbc lowering: a builtin called with a count of arguments its method does not take, where the count is known only when the
  call runs (`a.first(*[0, 5])`, `a.__send__(name, 1, 2)`), raises mruby's ArgumentError ("wrong number of arguments (given 2,
  expected 0..1)") instead of NotImplementedError. The counts come from the pinned mruby (`scripts/mrbbc-core-arity.rb` writes
  `tests/mrbbc/runtime/mrbbc_core_arity.inc`). A send of a name known at run time with a block and arguments (`each_slice`,
  `each_with_object`, `inject`, `gsub`, `fetch`, `step`, ...) runs the builtin; it raised NotImplementedError.
- mrbbc runtime: `String#to_str`; `Hash#value?` and `has_value?` ask the argument's `==` (as mruby); `Array#eql?` and `Hash#eql?`
  ask an element's `eql?` and no `hash`; `intersection` and `union` with several arguments make mruby's calls in mruby's order;
  an interpolation and `join` call a program's `NilClass#to_s`, and `join` no longer calls a program's `Integer#to_s` or
  `Symbol#to_s` (mruby does not).
