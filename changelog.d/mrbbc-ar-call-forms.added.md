- mrbbc lowers more call and block forms (found by compiling ActiveRecord 8.1.4.1 as one closed program):
  `raise Klass, message, backtrace` (the backtrace is checked and dropped) and `raise(*args)`; a call of a method a
  `define_method` of a run-time name made (`before_save { ... }`, `after_update :x, if: ...`, `f(*args)`) with a block, keywords or
  a splat; `UnboundMethod#bind_call` with a block, a splat or keywords (also `...`); `Array#bsearch_index` with a block;
  `select!(*args, &block)`, `keep_if` and `filter!` with a splat; `to_enum`/`enum_for` with keywords (`enum_for(:find_each, start: s)`),
  which the Enumerator's each passes on as keywords; `IO.popen` and `IO.pipe` (any form: NotImplementedError when they run);
  `undef_method(*names)`, `private_class_method(*names)`; a self call `format` with no argument when the program defines `format`;
  a self call of `sort_by`, `each_with_index`, `max_by`, `min_by` and `partition` with a block in a reopened core class or module.
  `scripts/mrbbc-gem-sources.rb`'s boot for ActiveRecord must also reference the autoloaded constants (`ActiveRecord::Base`,
  every `autoload`): `eager_load!` does not load `Base`, `ActiveSupport::CodeGenerator` or `ConnectionPool`, and the report then
  names their methods as "not defined by the program" (docs/notes/discourse-closed-world-audit.md, "ActiveRecord as a closed program").
