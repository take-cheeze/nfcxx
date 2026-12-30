- mrbbc: a program's `String#==`, `#!=`, `#<`, `#<=`, `#>` or `#>=` (a `def` in String itself) was not called when
  both operands were Strings; the operators, a `when` of a String literal and the builtins that compare with `==`
  (`include?`, `index`, `delete`, `count`, `assoc`, `Array#==`, `Hash#==`) now call it, as mruby does (`STR_OWN_OP`).
  Array's set operations (`-`, `&`, `|`, `difference`, `union`, `intersection`, `intersect?`, `uniq`) on Arrays that
  hold an instance of a program class with its own `==` ask that `==` up to 32 elements, as mruby does (`SET_SMALL`);
  a class with only `eql?` and `hash` is compared by those, as before. A sort block that returns a value that is
  neither a number nor nil fails as CRuby's `comparison of String with 0 failed`.
