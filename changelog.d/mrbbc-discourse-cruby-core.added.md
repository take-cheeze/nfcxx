- mrbbc lowers more CRuby core methods the Discourse census refused, with CRuby 4.0's semantics: `catch`/`throw` (a tag or
  none, values, ensure clauses on the way, `UncaughtThrowError`), `Exception#cause` (set by a raise in a rescue or ensure
  clause, and `raise ..., cause:`), `set_backtrace`, `backtrace_locations` and `full_message`, `caller` and
  `caller_locations` (one stand-in frame), `class_variable_get`/`_set`/`_defined?`, `class_variables`, `const_set`,
  `remove_instance_variable`, `instance_methods` and `public_instance_methods` of the program's classes, `Kernel#rand`,
  `srand`, `Random` and `Array#shuffle`/`sample` (CRuby's MT19937: seeded numbers match CRuby's), and `Enumerator::Lazy`
  chains (`map`, `select`, `reject`, `filter_map`, `take_while`, `take`, `each_slice`, `first`, `to_a`, `force`).
  See docs/notes/mrbbc-pathb.md, "CRuby core builtins of the Discourse census".
