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
- mrbbc: `reduce(:name)`, `send(name, ...)` and their kin reach core methods that only the closed-world prelude has;
  `define_method` and `define_singleton_method` take a Method object, and keep the keyword arguments of an UnboundMethod;
  `Struct.new("Name", ...)`; `Mod[key] = value` of a `[]=` that a class or a module defines on itself; `super` into a method of a C
  extension.
- The CRuby extension layer: `rb_call_super`, and nokogiri 1.19.7 builds, links into a closed program and is a test of its own.
- mrbbc: `Enumerator` is a class (`Enumerator.new { |y| ... }`, endless ones too, `Enumerator::Lazy` below it); `&obj` calls the `to_proc`
  that an object's class defines; `&:chomp` and other core methods as Symbol blocks; `IO#each` and the Enumerable methods of an open File;
  `String.try_convert` and its kin.
- mrbbc: `const_get(name, inherit)`; bare calls of Module's reflection methods in a class method; binary (`/n`) regexps with high bytes;
  every CRuby `Errno` name with its message; the `Warning` module and a program's own `Warning.warn`; `display`; `alias_method` of any
  Object method, `block_given?` included; `ARGV.extend(mod)`; a program's own `extend_object`; `private_constant` in a `class << self`
  body; `Integer#chr(encoding)`; `IO#seek` with a whence; and `method(:name)` of a core method that the prelude has.
- mrbbc: a class of `Struct` without members makes Struct classes (`class Options < Struct`, `Options.new(:a, :b) do ... end`), and a
  self call in a module's method runs the builtin when `self` is an Array, a String or a Hash and another class defines the name.
- mrbbc: `format` as a function, and accessors made at run time, work when a linked C extension has a method of the name.
- mrbbc: `extended` and `included` run right after each module is added, as in CRuby, also when one call names several modules.
- The CRuby extension layer: google-protobuf 4.36.2 builds, links into a closed program and is a test of its own (`rb_define_class_id`,
  `rb_obj_encoding`, `ruby/vm.h`).
- `scripts/discourse-world-sources.rb --defer-evaluated` and mrbc_rb's `FILE#D`: a file that only an evaluated string requires (a plugin's
  files, which `plugin.rb` requires) is compiled in but runs at that `require`. `scripts/mrbbc-eval-units.rb` makes a unit of each
  recorded `plugin.rb`. `--gem-specs FILE` gives the program `Gem::Specification`s of its bundle and `Kernel#gem`.
- mrbbc: a class's own `attr_accessor` is called in place of Module's, with `super` into Module's; `attr`; splatted accessor names when
  another class defines `attr_accessor`; a self call that an accessor made at run time might answer reaches `method_missing`;
  `deprecate_constant`; `Set#compare_by_identity`; `SyntaxError`; options of `File.read`; `Method#source_location` of a core method; `class << ENV`;
  `SignalException`; `require` through an alias; and `Enumerator::Lazy#next`, `peek` and `rewind`.
- mrbbc: an operator that a program adds to a core class (`Regexp#-`), `method_defined?` of a core class's own methods, and self calls of
  core methods in a method that a block defines (`Regexp.class_eval { def twice = source * 2 }`).
- Closed-world prelude: `Module#refine` and `Kernel#using`. A refined method goes to the class for every file; one that would replace a
  method the class has raises NotImplementedError.
- mrbbc: `__dir__` no longer returns a String that a collection has freed.
- mrbc_rb `--mruby41`: a string literal of more than 65,535 bytes is built from pieces; its length used to be cut to 16 bits.
- mrbc_rb `--mruby41`: a `return` at the top level of a file, and its `__END__`, end that file and not the files after it.
- mrbbc: `class Data` reopens the core class; `Data.define` in a program where another class has a `define`; and `File.delete` in one
  where another class has a `delete`.
- mrbbc: a call with a splat, or of a method that only a few classes have, reaches the receiver's `method_missing`; `IO#tty?` and `isatty`;
  and `public alias_method(:new_name, :old)`, whose value is the new name.
- Closed-world prelude: `Regexp.timeout` and `timeout=` (the value is kept, no match is stopped by it), and the objspace extension's
  methods, which raise NotImplementedError: they report on CRuby's own heap.
- The CRuby extension layer: mini_racer 0.22.1 with V8 links into a closed program and is a test of its own where the libv8-node gem is
  beside it. `rb_protect` and `rb_rescue` give an exception object for an error the runtime raised itself, and `rb_time_new` works in a
  program that does not call `Time.at`.
- mrbbc: a Proc's `call` with a splat or keywords, and `[]` with keywords, in a program where another class has a `call`; `File.foreach`;
  `File.link`; and `File.split` beside a program's `split`.
- `mrbbc_lower`: a program of 4000 files lowers about four times as fast (437 s to 116 s), with the same output: quadratic steps in the
  instance variable tables, the source positions and the core class lookup are gone. `tests/bc2cpp/mrbbc_prelude.rb` runs its programs in
  parallel (`MRBBC_PRELUDE_JOBS`), takes names to run alone, and reports every failure.
- `scripts/discourse-world-sources.rb --namespaces DIR`: a source for each module that Zeitwerk makes for a directory without a file of
  its own (`lib/second_factor/` is `SecondFactor`); the Discourse world has 57 of them.
