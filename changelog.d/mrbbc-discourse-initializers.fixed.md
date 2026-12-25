- mrbbc: `Kernel.raise` and the other Kernel functions called on Kernel reach Kernel's, also in a class that defines the name; `Array#grep_v`, `chunk`, `chunk_while` and `slice_when` no longer recurse without end; a blockless `reject` or `select` can end a `rescue` region; `const_defined?` takes a path, `method_defined?(:each)` is false for a class without it, `nil <=> nil` is 0, and `min`, `max`, `sort` and `sort_by` work on such values and with a block. A `def` in a block that `instance_exec` runs is the object's own method; keywords kept by `ruby2_keywords` reach `initialize` and `method_missing` through a splat; a class answers `respond_to?` and `call` by its own `respond_to_missing?` and `method_missing`; `Regexp::MULTILINE` and `Float`'s constants are found from inside their class; `index` without a block, `Dir.each_child` and `Dir.foreach` work; and a required file with no statement loads.
- mrbbc: an open File reads by name what it reads directly (`gets(chomp:)`, `readlines(chomp:)`, `read(n)`, the modes `r:utf-8` and
  `r:bom|utf-8`); methods of modules included into a program's subclass of String, Hash or Array run under a builtin's name;
  `binding` (its `receiver`; the `local_variable_*` methods raise NotImplementedError); `Regexp.union` and `Regexp.escape` of a Symbol;
  `nil.to_f`; `subclasses` of a singleton class; `BasicSocket.for_fd` and `IO#wait` with events; `super` in a class method
  reaches the instance methods of Class and Module; a `require_relative` of a computed name.
- `mrbbc_lower`: functions that need more registers than the ranges they were given no longer reuse them.
- The CRuby extension layer: a `break` or `return` of a block passes `rb_protect` and `rb_ensure` with its value (psych's `parse` returned
  nothing), `rb_io_wait` returns the events that are ready, and an extension can be required by its path.
- `scripts/discourse-world-sources.rb --waiting` lists the application's files that the recorded boot did not load (`lib/` and the plugins'
  `lib/`) as well, so that a request can autoload them; a gem's file whose own load failed is a missing feature.
- mrbbc's closed world: a `super` in a method called through an alias of a subclass goes on after the class that has the method, as in
  CRuby (it found the same method again). `scripts/mrbbc-eval-units.rb` runs a string that was evaluated in a singleton class with that
  class as `self`.
- mrbbc: `alias $new $old` in a program with more than 256 symbols before it is applied (the reads of `$new` were nil), and
  `x.singleton_class.class_eval { }` (also `alias_method`, `define_method`, `remove_method`, `prepend`) defines on the singleton class when the
  program has a method of that name itself (ActiveSupport's `Kernel#class_eval`); it went to `x`. `class_eval(...)` forwards its block.
- mrbbc: a `WeakRef` forwards the methods it has none of itself, and `respond_to?`, to its object (ActiveRecord's pool reaper).
- `scripts/mrbbc-eval-units.rb`: the row reader that mini_sql evaluates for each list of columns has no recorded source for the columns
  of another database; the closed world builds it from the string (`TEMPLATES`).
- mrbbc: `super` in a program's own `freeze`, and `remove_const` of a constant whose autoload still waits (it loads nothing).
- mrbbc: Active Model's attribute methods for columns the recorded boot did not have (`TEMPLATES` of `scripts/mrbbc-eval-units.rb`), `Hash#flatten`,
  a computed `send` of a name that no method of the receiver answers (NoMethodError or `method_missing`, not NotImplementedError), and
  `public_send` to a `method_missing`.
- `scripts/discourse-world-sources.rb --waiting`: the files of a gem that only an `autoload` names and the recorded boot did not load are in the
  world too (about 480 for Discourse: `ActiveSupport::Multibyte::Chars`, Rack's and aws-sdk's), as files that wait.
- mrbbc: `Time#subsec` and `to_r`, and a Rational given to `Time.at`, `Time.utc`, `+` and `-`; `include(*modules)`, `extend(*modules)` and
  `prepend(*modules)` in a program that has its own methods of those names; a constant's miss no longer walks every class once one was removed
  (60% of the time that Discourse's eager load took).
- `mrbc_rb`: a `for` over an Array literal of more than one line.
- mrbbc: `Marshal.dump` and `Marshal.load` write and read CRuby's format 4.8 (hooks, structs, subclasses, links, times, `proc:` and `freeze:`)
- mrbbc: `Range.new`, `Set.allocate`, `singleton_class.ancestors` of an object, and `Struct#instance_variables` without the members
- mrbbc: a `method_missing` proxy answers `each` and the other iterators, a method that forwards `(...)` to a core method of its name runs it, and a
  computed send reaches a C extension's method
- mrbbc: the strings that `delegate` evaluates in files that only an autoload loads are compiled
- cruby_compat: `rb_time_nano_new` and `rb_time_timespec_new`
- mrbbc: `(class << x; self; end)` is `x`'s singleton class (it was `x`), `define_method(name, ->(a) { super(a) })` reaches the defined method's
  superclass, `initialize_dup` and `initialize_clone`, `super` in an `initialize_copy` of a core subclass, a subclass's own `self.[]`, `Array[a, b]`
- mrbbc: `Integer()`, `Float()` and `Array()` of a program's objects, `String#to_r` with text after the number, `attr_accessor` called on a class
  that has a `method_missing`, and RbConfig's library directories
- `scripts/discourse-world-sources.rb --waiting`: a gem's file that the application requires only in a method (`require: false` in the Gemfile) is in
  the world, as a file that waits
- `mrbc_rb --mruby41`: a forward jump over more code than its 16 bits hold (aws-sdk-s3's endpoint rules) goes on through a nearer jump
- mrbbc: `alias_method :require, :require` (bootsnap) of a builtin defines nothing; every `require` was a NoMethodError in a program that has one
- In a program that names `remove_const`, the body of a `class << obj` no longer takes the constant scope of the class body around it. `itself(arg)` reaches the program's own method. `RUBY_REVISION`.
- `scripts/pathb-c-split.rb` runs only as many functions at a time as the free memory holds, and `--resume` goes on from the objects of a stopped run.
- mrbbc: `super` to an alias of a core method no longer runs its target twice, an alias of `send` takes any arguments and a block, `GC.stat(key)`, a `WeakRef`'s own methods beside a program's `__getobj__`, `super` to `Kernel#warn`, `puts` and `print`, and `Kernel.warn` as the module's own function; constant lookups in class bodies and new frozen literals no longer scan lists (the Discourse boot takes 75 s instead of more than 120 s).
- mrbbc: `Array.new(n)` with a block that breaks, `Array.new(n, &blk)` and `Array.new(n, &:name)` run the block in a program that defines a `new` of its own.
