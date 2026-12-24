- `scripts/discourse-world-sources.rb --split-requires` lists a file that loads another one (a `require` or an autoload) after its own code as parts
  (`FILE#L<first>-<last>`) around it, so a closed program runs the files in the order CRuby's boot did. The Ruby emitter reads such a
  part with `--mruby41` (the file's other lines are blank, so names and line numbers stay). Test: `tests/bc2cpp/mrbbc_split_requires.rb`.
  The places come from `scripts/discourse-discover.sh`, which records where each file was loaded from.
- `scripts/mrbbc-eval-units.rb` also makes units of the strings that `Kernel#eval` runs when they do not depend on their caller
  (forwardable.rb's `def_delegators` and others), and of the `class_eval` strings that define classes or constants. Tests:
  `tests/bc2cpp/mrbbc_forwardable.rb`, `tests/bc2cpp/mrbbc_eval_scope.rb`.
- `scripts/mrbbc-cx-ext.rb` links erb's `erb/escape` extension.
- A class body's nested `autoload` wins over an outer constant of the name in a program that names `remove_const`. A `super` to a core class's own method (`super` in `map` of a subclass of Array) no longer keeps the program from defining a method of that name at run time. The world's source list records the native extensions that only files the boot did not load require, so their `require` is a LoadError (bootsnap). A trimmed runtime drops the whole core method lists again.
