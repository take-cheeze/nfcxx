- mrbbc: a method's function takes the argument count and the keyword flag as one word, `mrb_mN(ret, argv, blk,
  argc << 2 | kw)`, four parameters and none on the stack; `mrbbc_user_call_kw` packs them for its table, and
  `mrbbc_method_enter_bind4` takes the word as it is. The Wio Terminal world is about 17 KB smaller.
