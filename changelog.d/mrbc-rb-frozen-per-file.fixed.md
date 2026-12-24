- `mrbc_rb --mruby41`: each file of a program has its own `frozen_string_literal` comment, as in CRuby; the first file's was every file's, so a
  literal of a file without the comment raised FrozenError when it was changed.
- mrbbc: `find`, `reject`, `each_with_index` and the like of an `Enumerator::Lazy` in a program that includes Enumerable into a class of its own.
