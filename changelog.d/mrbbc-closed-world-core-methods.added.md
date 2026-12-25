- mrbbc's closed world: `super`, `alias`, `instance_method` and `send` of a core class's builtin methods reach them, through the
  prelude's `__super__` methods; core iterators without a block return Enumerators; `warn` takes `uplevel:` and `category:`; `caller`
  and `warn` work in a program that defines the name on some class; `private_constant` of an autoloaded name; `Process`, `GC`, `Math`,
  `ObjectSpace` and `Random` can be reopened. Tests: `tests/mrbbc/prelude/`.
- mrbbc lowers a `class` in a block, and `[1].include?(a: 1)` (a core method's last argument as a brace-less hash). `module A::B` in the
  body of another module has the right scope name, so its constants are found.
