- mrbbc: a `define_method(name) { ... }` in a class body whose block reads and writes no local of an enclosing scope is lowered
  as a static method (a def row in the class's table, with no block, proc or closure made at run time). Other define_method sites
  stay dynamic. `tests/mrbbc/lower/define_method_static.rb`.
