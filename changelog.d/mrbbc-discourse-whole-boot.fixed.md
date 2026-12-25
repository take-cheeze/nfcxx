- mrbbc: a `def` in a block (`included do ... end`, a DSL's block) of a program with more than 16383 methods was defined on Object.
- mrbbc: `NameError#name` and `receiver`, `NoMethodError#args`, `KeyError#key` and `receiver`, and the keywords of their `new`; the
  runtime's own error classes (`class StandardError`, `class KeyError`) can be reopened; a missing constant's message has its scope
  (`uninitialized constant X::Y`).
- mrbbc: an instance of a subclass of Module whose `initialize` only sets instance variables is a module; `include` in a `class << self`
  body gives the singleton class to the module's `included` and `append_features`; a computed `send` finds a method that
  `define_method` or `define_singleton_method` made; `singleton_class.send(:ruby2_keywords, name)`.
- mrbbc: `Proc#call(...)` in a program that defines `call` passes the block on.
- mrbbc: singleton methods of a constant that holds an Array (`NONE = []; def NONE.[](i) = false`), and the `[]` and `[]=` of a subclass
  of Array; `Array#*` of a String held in a variable; Symbol blocks (`&:name`) on classes; `String#start_with?` of a Regexp.
- mrbbc: `File.readlink`, `File.path`, `File#external_encoding`, and `ARGF` as a value.
- `scripts/mrbbc-eval-units.rb`: a string evaluated in a class with a private constant in its path (Active Record's
  `GeneratedAssociationMethods`) compiles without naming that constant.
- The CRuby extension layer: psych 5.3.1 against the system's libyaml and landlock 0.6.0 link into a closed program; `rb_path2class`
  and `new` with up to eight arguments.
- `mrbbc_lower` and mrbc_rb: the whole Discourse world (9427 files) compiles in 11 minutes; mrbc_rb takes 48 s for 4400 files (171 s
  before) and its memory grows with the size of the program, not with its square.
- mrbbc: `Module#autoload` of a file that waits (`FILE#D`) requires it at the first use of the constant, through the program's own
  `require` (Zeitwerk's), and `load` runs such a file each time; `scripts/discourse-world-sources.rb --waiting` lists what
  `Rails.application.initialize!` loads that way, with the initializers and routes, which the world lacked.
- mrbbc: `method` and `instance_method` of builtin methods by name and their `owner`; a module prepended into one that a class extends;
  classes with a core superclass in `class << self`; `Class#attached_object`; blocks with a trailing comma (`|name, |`); constants of
  included modules in `const_get`; regexps of bytes joined and interpolated; Ranges stepped by Rationals; `0.1r` is exact.
- mrbbc: classes are found by name through a hash index (the boot of the whole world took over 400 s, and now less than a minute).
- mrbbc: backtraces of a program with more than 4095 files named the wrong file.
- mrbbc: a `def` or a visibility word in a `begin`, `rescue` or `ensure` clause of a block made the lowerer emit IR that did not compile.
- mrbbc: `sort`, `sort_by`, `min_by` and `max_by` of classes and of Arrays that hold objects use their own `<=>`; `Time.at` with a unit or
  a zone through an alias; the keywords that a `ruby2_keywords` method passes on to an aliased builtin; a self call of a core method that
  only the prelude has (`subclasses` in a class method) raised NoMethodError.
