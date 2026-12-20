- mrbbc: `Module#protected_instance_methods` (a program class's protected methods; a core class has none), and
  `public_instance_methods` / `instance_methods` of Time (the table behind `Method#parameters` of the core classes now covers
  Time, with Comparable, Object, Kernel and BasicObject behind it, and a method the program adds to Time): what delegate.rb's
  `DelegateClass(::Time)` reads (ActiveRecord::Type::Time). Tests `protected_instance_methods`, `core_public_instance_methods`.
- mrbbc: `Proc#ruby2_keywords` (no argument) answers the Proc itself, as CRuby's does (it was nil, so
  `define_method(m, Delegator.delegating_block(m))` of delegate.rb saw no block). Test `proc_ruby2_keywords`.
