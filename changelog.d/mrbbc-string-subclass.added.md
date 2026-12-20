- mrbbc: a program's subclass of String works (`class SqlLiteral < String`, ActiveSupport's `SafeBuffer` and `StringInquirer`,
  Arel's `SqlLiteral`). An instance is a String (`MStr.sub`, in the padding after `enc`, so a plain String costs nothing: the
  bytes are in a buffer of their own and the class and the holder of its instance variables take the inline buffer's place) that
  every builtin reads as a String and the program's methods, operators (`+`, `[]`, `==`, `<=>`), `initialize`, `method_missing`
  and `respond_to_missing?` run on; the String methods that make a new String give a plain String (Ruby 3's), `to_s` of an
  instance is a copy, `dup` and `clone` keep the class and the instance variables. `super` of an overriding `initialize`, `+`,
  `[]`, `<<`, `concat`, `to_s` and the other one- and no-argument builtins reaches String's (`str_super`: the builtin runs on a
  plain copy of the bytes, and the changing ones copy the result back). Instance variables of a String, Hash or Array subclass
  instance (`class InheritableOptions < Hash`, `@parent`) are an Object held by the instance (the Hash's and Array's has room
  after the record, `MULTI_SUBCLASS`), and a Hash subclass's `super() { |h, k| ... }` sets the default proc. New lower programs
  `string_subclass.rb`, `string_subclass_ivars.rb`, `string_subclass_sql.rb` and `hash_subclass_ivars.rb`;
  `tests/bc2cpp/mrbbc_string_subclass.rb` compares them with CRuby in all layouts with stress GC. `rterr/core_string_subclass`
  is gone: it expected the refusal.
- mrbbc: ActiveRecord's boot gaps after ActiveModel: a keyword default that names an earlier keyword (`instance_reader:
  instance_accessor`) reads its local in `mrbc_rb --mruby41` (the closed world's route); `Module#constants` leaves out Object's
  and includes the modules' (the eval units' `MRBBC_EVAL_UNITS` was in every class's); `send` of a program that defines `send`
  for another class (concurrent-ruby's `Agent#send`) is the builtin for the other receivers; `private`, `public` and
  `protected` take a String name; `respond_to?` of a class does not answer a private singleton method and does answer one of
  an extended module; a program's `append_features` (ActiveSupport::Concern's) runs in place of the inclusion, and its `super`
  makes it (`module_append_features.rb`); `module_eval` / `class_eval` of a String on the singleton class of a class
  (`class << self; delegate ...`) runs the class's `instance_eval` unit; the source-list tool moves a file that a trailing
  `require` of another file loaded to before it (`errors.rb` ends with `require "active_record/associations/errors"`:
  `MrbbcGemSources.hoist_tail_requires`); the prelude has the C part of psych (`Psych::Parser`, `Handler`, `Emitter`, the
  visitors' bases) so that `require "yaml"` loads.
