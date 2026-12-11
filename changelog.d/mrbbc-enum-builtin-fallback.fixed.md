mrbbc: when the program also defines a method of the name (mruby's Enumerable in Ruby defines many), a call whose
receiver's class the lowering does not know still reaches the builtin with a block for an Array, a Hash, a Range or a
String: `inject`, `reduce`, `count`, `none?`, `delete_if`, `sort`, `sort!`, `each_cons`, `each_slice`, `step`, `sub`,
`gsub`, `sub!`, `gsub!` and `scan` (`zip` already did), and `inject`/`reduce` of a Symbol. It raised NoMethodError
there; rpg-maker-clone's battles hit it (`side.reduce(0) { ... }`).
