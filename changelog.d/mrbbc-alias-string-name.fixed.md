- mrbbc runtime: `alias_method` and `private_class_method` with String names copy the name. They used
  to keep a pointer to a stack buffer as the method entry's name and the symbol table's, so a later deep call could make
  the aliased method undefined (`tests/mrbbc/lower/meta_alias_string_kept.rb`).
