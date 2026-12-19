mrbbc keeps builtins the program shadows by name, and answers two more builtin forms (the WOLF RPG Editor engine needs these):
- `Array#pack`, `String#unpack` and `#unpack1` run on a receiver the program's `pack`/`unpack`/`unpack1` lookup finds no
  method for (a program `Archive.pack` no longer turns `[..].pack("C*")` into a NoMethodError).
- `respond_to?(:b)` answers String's builtin `b` (true for a String) instead of raising NotImplementedError, and
  `Hash#each_key`/`#each_value` take a Symbol's block (`each_value(&:dispose)`).
