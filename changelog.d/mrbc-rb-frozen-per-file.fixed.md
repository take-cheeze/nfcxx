- `mrbc_rb --mruby41`: each file of a program has its own `frozen_string_literal` comment, as in CRuby; the first file's was every file's, so a
  literal of a file without the comment raised FrozenError when it was changed.
- mrbbc: `find`, `reject`, `each_with_index` and the like of an `Enumerator::Lazy` in a program that includes Enumerable into a class of its own.
- mrbbc: `to_i`, `to_a`, `concat` and `each_slice` of a value that has none raise NoMethodError, which a program rescues, and not
  NotImplementedError; `eql?` of any two objects; a WeakRef passes a call to its object also when a core class has a method of the name;
  a send of a name made at run time that no method has is a NoMethodError when the build keeps every method's name.
- The CRuby extension layer: `rb_class_new_instance` of an exception class without an `initialize` of its own (Oj's parse errors).
