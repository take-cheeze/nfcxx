- mrbbc C backend: a `char` data item with NUL bytes before its last byte (a `def` table's string) no longer overflows its array in
  the emitted C (`scripts/pathb-c-emit.rb` left the trailing NUL in the literal, which the compiler adds again).
