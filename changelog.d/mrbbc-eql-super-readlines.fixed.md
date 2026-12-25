- mrbbc: `super` in a program's `eql?` is the identity also when the class has its own `hash` (it recursed until the stack ended), and
  `File.readlines(path, chomp: true)` works.
