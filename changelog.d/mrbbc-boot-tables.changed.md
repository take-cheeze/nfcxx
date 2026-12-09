- mrbbc lowers the boot-time code of class bodies and the main program smaller: a run of defs (`def`, `def self.x`, a
  `class << self` body's, an accessor list) is one `mrbbc_def_table` call over a static table, a straight run of literal
  loads (the symbols, integers, strings, hashes and arrays of a constant table) is one `mrbbc_lit_run` call over a byte
  code, a def's symbol is not stored when the next instruction overwrites it, equal string literals share one data item,
  and the C backend emits a NUL-terminated data item as a string literal, which the compiler and linker merge.
