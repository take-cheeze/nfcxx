- mrbbc: a protected class method called from a related class, `File` and `Dir` class methods in a program with instance methods of the same
  names, `klass.private_class_method :new, :allocate`, methods added to `Enumerable` called on the core collections, `new_cond` of a monitor,
  `IO#path` of the standard streams, `Struct#size`, `Encoding#dummy?` and `TOPLEVEL_BINDING`.
- mrbbc: instances of a subclass of `Module` are modules (`class Mod < Module` whose `initialize` calls `include`, `define_method` or
  `attr_*`), `attr_reader` and its kin of computed names work on `self` in a method, `private(*names)` works in a program that has a
  method called `private`, and `ObjectSpace.define_finalizer` runs its finalizers when the program ends.
- mrbbc: `super` from a module that a class or an object extends reaches the next extended module; `class_eval`, `module_eval` and their
  kin work on a `singleton_class` value and in a program that defines `Kernel#class_eval`; `private_constant` in a method;
  `singleton_class.include?`; methods added to `Numeric` under another core class's name; `instance_method(:initialize)` of a class
  without one; `respond_to?` of a Proc or Method; `Kernel#String`; and Kernel functions (`rand`, `loop`, `Integer()`, ...) called in a
  program where some class or extension has a method of the name.
- `scripts/mrbbc-eval-units.rb`: a recorded string of several methods is a unit for each, so another order of them runs too.
- `scripts/mrbbc-cx-ext.rb`: the ffi extension (against the system libffi) can be linked into a closed program.
