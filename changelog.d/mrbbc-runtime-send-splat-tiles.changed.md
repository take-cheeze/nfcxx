- mrbbc runtime: the calls optcarrot's frame spends its runtime time in have short ways for their common operands, each in a
  small function in front of the general one. `send(*table[i])` of a plain Array runs the method the runtime's table keeps
  for the name on a vector of the stack (`mrbbc_send_splat`); `send(name, x)` takes that answer from a cell of the site
  (`mrbbc_find_dyn_c`); `a[i, n] = b` of n elements inside a plain Array copies them in (`mrbbc_ary_splice`); `a.rotate!(k)`
  of 2k elements swaps the halves (`mrbbc_send_more`); `Integer#[]` of two small Integers and `step`'s small Integers are
  answered on the words (`mrbbc_getidx`, `mrbbc_it_next`). The runtime's share of an optcarrot frame is 7.0 million
  instructions where it was 10.5 million. `tests/mrbbc/lower/send_splat_kept.rb`, `ary_splice_rotate.rb`, `int_bit_step.rb`.
