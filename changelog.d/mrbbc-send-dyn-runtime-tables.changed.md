- mrbbc: a `send(name, *args, &block)` site no longer lowers a branch for each builtin name it may reach. The zero-argument
  names go through the runtime's by-name table (`mrbbc_send_zero_dyn`, the Symbol blocks' table) and an Array's iterators
  (`map`, `select`, `reject`, `find`, `any?`, `all?`, `count`, `flat_map`, `filter_map`, `partition`, `each_with_index`,
  `each`) run in C (`mrbbc_enum_named`); a Hash's, Range's and Set's `map`, `each`, `select` and `reject` are still lowered.
  41 such sites went from 70,859 to 53,350 IR lines and from 4.3 s to 3.2 s to build; the one-argument names are the rest.
