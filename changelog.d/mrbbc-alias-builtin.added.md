- mrbbc: `alias` and `alias_method` of a builtin method the program does not define (`alias_method :blank?, :empty?` in `Array`,
  `Hash`, `Set`, `Symbol`; `alias text to_s`): the new name runs the zero- or one-argument builtin by its old name on the
  receiver (also through `send`, `method` and `respond_to?`). With it, reopening `Time`, a self call of a builtin's name
  in a reopened core class and a constant of a reopened core class read in its methods, the ActiveSupport boot completes as a
  closed program and the native build prints CRuby's output (`tests/mrbbc/lower/alias_builtin.rb`, `reopen_time.rb`,
  `core_self_builtin_defined.rb`, `core_class_const.rb`).
