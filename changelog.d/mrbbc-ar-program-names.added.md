- mrbbc lowering: a call with keyword arguments or a block of a method that a `define_method` or `define_singleton_method` of a
  computed name makes at run time (`define_singleton_method("after_#{kind}")`, ActiveModel's `after_create`) is looked up at run
  time as the call without them is, not refused. A blockless `times`, `each_byte`, `each_char` or `each_line` whose value is kept
  (not consumed by the next call) is the Enumerator of `to_enum(:name)` (`mrbbc_to_enum`, a producer the runtime knows) instead of a
  refusal. Most `SEND of method 'X' is not lowered yet` refusals of an ActiveRecord closed program named methods the program
  does define in files its boot never loaded (`ActiveRecord::Base`, `ConnectionPool`, `schema_definitions.rb`, ...): a source list
  that walks the autoload constants (`docs/notes/discourse-closed-world-audit.md`) drops them.
