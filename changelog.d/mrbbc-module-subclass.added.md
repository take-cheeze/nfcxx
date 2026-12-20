- mrbbc: a class that inherits `Module` (`class Foo < Module`, ActiveModel's `AcceptsMultiparameterTime` and
  `SecurePassword::InstanceMethodsOnActivation`). `Foo.new(...)` makes a real module value that carries its class: Foo's
  instance methods answer calls of the value after its own singleton methods, `class`, `is_a?(Foo)` and `Foo === mod` see Foo,
  and Foo's `initialize` runs with the module as self (`include`, `define_method`, `attr_reader`, `private`, `super(&blk)` as
  `Module.new`'s block). `include Foo.new(...)`, `extend` and `prepend` take it as any module. Closed world: a program with such a
  class turns the direct static rules off (`direct_disabled`), as a prepend or an alias does, since a method of Foo has a module,
  not an instance with Foo's ivar layout, as self. Tests `module_subclass`, `module_subclass_break`.
