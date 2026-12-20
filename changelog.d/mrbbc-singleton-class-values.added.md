- mrbbc: `singleton_class` is a value (`mrbbc_singleton_class`): one hidden-class object per class, module or object that
  prints as `#<Class:Foo>`, answers `singleton_class?`, and whose reflective calls (`attr_*`, `define_method`,
  `alias_method`, `remove_method`, `undef_method`, `private`/`public`/`protected` of names, `include`, `prepend`,
  `instance_methods`, `method_defined?`, and a program's own Module methods such as ActiveSupport's `redefine_method`) are
  its owner's singleton operations (`mrbbc_mod_op`); `undef_method` in a `class << obj` body lowers too.
  `tests/mrbbc/lower/singleton_class_values.rb`, `singleton_class_module_methods.rb`.
